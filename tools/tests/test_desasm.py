# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/desasm.py (`xd desasm`) sur une image construite à la main : bornes de fonctions, branchements, arguments."""
import os
import struct
import sys
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import cibles  # noqa: E402
import desasm  # noqa: E402

BASE = 0x82000000
BLR, NOP = 0x4E800020, 0x60000000


def b(delta, lien=0):
    return 18 << 26 | delta & 0x03FFFFFC | lien


def bc(bo, bi, delta):
    return 16 << 26 | bo << 21 | bi << 16 | delta & 0xFFFC


def code(mots, pdata=()):
    """Code sans XEX : `pdata` = [(début, longueur en octets)] ; les autres fonctions ne sont connues que par leur début."""
    img = types.SimpleNamespace(base=BASE, text_lo=0, text_hi=4 * len(mots), text_words=mots, data=struct.pack(f">{len(mots)}I", *mots), fstarts=sorted(d for d, _ in pdata),
                                flen=dict(pdata), words=lambda a, n: mots[(a - BASE) // 4:(a - BASE) // 4 + n],
                                func_of=lambda a: next(((d, n) for d, n in pdata if d <= a < d + n), None))
    c = object.__new__(desasm.Code)
    c.img, c.noms, c.roles, c.debuts = img, {BASE + 8: "NtClose"}, {BASE: "Resolve"}, set(img.fstarts)
    c.cible = types.SimpleNamespace(nom="essai", roles=lambda: {"Resolve": BASE}, gen=None, version=None, module=None)
    c.tri = sorted(c.debuts)
    return c


class Bornes(unittest.TestCase):
    def test_fin_estimee_apres_les_sauts_vus(self):
        c = code([bc(12, 2, 12), NOP, BLR, NOP, BLR, NOP])       # beq par-dessus le premier blr
        self.assertEqual(c.fin_estimee(BASE), BASE + 20)

    def test_fin_estimee_saut_final(self):
        self.assertEqual(code([NOP, b(-0x100), NOP, BLR]).fin_estimee(BASE), BASE + 8)      # b vers l'arrière = fin (appel terminal)

    def test_fin_estimee_en_fin_d_image(self):
        c = code([NOP, NOP, BLR])
        lus = c.img.words
        c.img.words = lambda d, n: self.assertLessEqual((d - BASE) // 4 + n, 3) or lus(d, n)       # la vraie lecture échoue au-delà de l'image
        self.assertEqual(c.fin_estimee(BASE + 4), BASE + 12)

    def test_pdata_puis_table_puis_rien(self):
        c = code([NOP, BLR, NOP, NOP, BLR, NOP], pdata=[(BASE, 8)])
        self.assertEqual(c.fonction(BASE + 4), (BASE, BASE + 8, ".pdata"))
        c.debuts.add(BASE + 8)
        c.tri = sorted(c.debuts)
        self.assertEqual(c.fonction(BASE + 12)[:2], (BASE + 8, BASE + 20))
        self.assertIsNone(c.fonction(0x90000000)[1])

    def test_appelants(self):
        c = code([b(8, 1), BLR, NOP, b(-4), BLR], pdata=[(BASE, 8), (BASE + 8, 12)])
        self.assertEqual([(a, l) for a, t, l in c.branches if t == BASE + 8], [(BASE, 1), (BASE + 12, 0)])


class Chargement(unittest.TestCase):
    def image(self, option):
        xex = b"XEX2" + bytes(16) + struct.pack(">I", len(option)) + b"".join(struct.pack(">II", k, v) for k, v in option.items())
        return types.SimpleNamespace(base=0x10000000, xex_bytes=xex, _read_imports=mock.Mock(), _pdata=mock.Mock())

    def test_base_du_xex(self):
        i = self.image({0x10201: 0x913E0000})       # hud : base PE 10000000
        cibles.recale(i)
        self.assertEqual(i.base, 0x913E0000)
        i._read_imports.assert_called_once()
        i._pdata.assert_called_once()

    def test_base_identique_ou_absente(self):
        for option in ({0x10201: 0x10000000}, {}):
            i = self.image(option)
            cibles.recale(i)
            self.assertEqual(i.base, 0x10000000)
            i._pdata.assert_not_called()


class Texte(unittest.TestCase):
    def test_branchements_conditionnels(self):
        self.assertEqual([desasm.saut(bc(bo, bi, 8)) for bo, bi in ((12, 2), (4, 26), (16, 0), (12, 0), (4, 1))], ["beq", "bne cr6,", "bdnz", "blt", "ble"])

    def test_indication_au_processeur_nommee(self):
        c = code([0x7FFFFB78, NOP, BLR])
        with mock.patch.object(desasm, "asm", lambda mots: ["mr r31, r31", "nop", "blr"]):
            self.assertEqual([t for _, t in desasm.lignes(c, BASE, BASE + 12)], ["db16cyc ; attente active ou délai", "nop", "blr"])

    def test_signe(self):
        self.assertEqual([desasm.signe16(v) for v in (0x7FFF, 0x8000, 0xFFFF)], [32767, -32768, -1])


class Arguments(unittest.TestCase):
    def setUp(self):
        self.c = code([0x82000010, 0x82000008, NOP, NOP, BLR])

    def test_formes(self):
        for quoi, attendu in (("0x82000008", (BASE + 8, None)), ("sub_82000004", (BASE + 4, None)), ("82000004-82000010", (BASE + 4, BASE + 16)),
                              ("82000000[4]", (BASE + 8, None)), ("Resolve", (BASE, None)), ("NtClose", (BASE + 8, None))):
            self.assertEqual(desasm.resout(self.c, quoi), attendu, quoi)

    def test_nom_proche_propose(self):
        with self.assertRaisesRegex(cibles.Introuvable, "NtClose"):
            desasm.resout(self.c, "close")
        with self.assertRaisesRegex(cibles.Introuvable, "hors de l'image"):
            desasm.resout(self.c, "82000000[0x4000]")


if __name__ == "__main__":
    unittest.main()
