# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/d3d_match.py : controles et lectures sur des fonctions PowerPC construites a la main (aucun fichier de jeu)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import d3d_bench  # noqa: E402
import d3d_match as m  # noqa: E402

BASE = 0x82000000
BLR = 0x4E800020


def d_form(op, rt, ra, imm):
    return op << 26 | rt << 21 | ra << 16 | imm & 0xFFFF


def addi(rt, ra, imm):
    return d_form(14, rt, ra, imm)


def lis(rt, imm):
    return d_form(15, rt, 0, imm)


def lwz(rt, ra, imm):
    return d_form(32, rt, ra, imm)


def stw(rt, ra, imm):
    return d_form(36, rt, ra, imm)


def mr(ra, rs):
    return 31 << 26 | rs << 21 | ra << 16 | rs << 11 | 444 << 1


def slwi4(ra, rs):
    return 21 << 26 | rs << 21 | ra << 16 | 4 << 11 | 27 << 1


def add(rt, ra, rb):
    return 31 << 26 | rt << 21 | ra << 16 | rb << 11 | 266 << 1


def bl(delta):
    return 18 << 26 | delta & 0x03FFFFFC | 1


class FausseImage:
    """Ce que les controles lisent d'une Image : des mots a partir de BASE."""

    def __init__(self, mots):
        self.text_words = mots

    def idx(self, a):
        return (a - BASE) // 4

    def words(self, a, n):
        i = self.idx(a)
        return self.text_words[i:i + n]


class Traits(unittest.TestCase):
    def test_constantes_et_decalages(self):
        consts, offsets = m.traits([lis(11, 0xC000), lwz(10, 3, 0x2F00), addi(9, 3, 0x480), stw(10, 1, 0x200), addi(3, 0, 0x2201)])
        self.assertEqual([v for _, v in consts], [0xC000, 0x2201])
        self.assertEqual([v for _, v in offsets], [0x2F00, 0x480])      # la pile (r1) n'est pas une structure

    def test_adresse_invitee_ecartee(self):
        self.assertEqual(m.traits([lis(11, 0x82BC), lwz(10, 11, 0x1234), addi(11, 11, 0x5678)]), ([], []))

    def controle(self, ref, jeu):
        consts, offsets = m.traits(ref)
        img = FausseImage(jeu)
        return m.check_traits(img, {"consts": consts, "offsets": offsets}, {"addr": BASE, "count": len(jeu), "mapping": {k: k for k in range(len(ref))}})

    def test_glissement_commun_admis(self):
        ref = [lwz(10, 3, 0x1000 + 4 * k) for k in range(5)]
        tenus, attendus, glissements = self.controle(ref, [lwz(10, 3, 0x0F00 + 4 * k) for k in range(5)])
        self.assertEqual((tenus, attendus, glissements), (5, 5, [-0x100]))

    def test_glissements_desordonnes_refuses(self):
        ref = [lwz(10, 3, 0x1000 + 4 * k) for k in range(5)]
        tenus, attendus, _ = self.controle(ref, [lwz(10, 3, 0x2000 + 0x130 * k * k) for k in range(5)])
        self.assertEqual((tenus, attendus), (0, 5))


class Voisines(unittest.TestCase):
    def test_avant_ou_apres_l_ancre(self):
        # EndVertices (3 instructions) 16 octets avant BeginVertices (XDK 8276) ou juste apres sa fin (XDK plus anciennes)
        ancre = {"addr": 0x82130D90, "count": 100}
        self.assertEqual(m.neighbours_of(ancre, 3), (0x82130D90 + 400, 0x82130D80))


class Vote(unittest.TestCase):
    def test_trois_voix_voisines(self):
        voisins = [("f", 0x2F00, -8), ("f", 0x2F04, -8), ("f", 0x2F08, -8), ("autre", 0x2F00, 64)]
        self.assertEqual(m.voted_offset(voisins, "f", 0x2F04), (0x2EFC, 3))

    def test_une_voix_ne_suffit_pas(self):
        self.assertIsNone(m.voted_offset([("f", 0x2F00, 4)], "f", 0x2F00))

    def test_voix_partagees(self):
        self.assertIsNone(m.voted_offset([("f", 0x2F00 + 4 * k, 4 * (k % 2)) for k in range(6)], "f", 0x2F00))


class Confiance(unittest.TestCase):
    def test_xdk_sans_famille_admise_si_tout_concorde(self):
        self.assertGreaterEqual(m.confidence(0.75, 0.3, 4, 4, calls=(3, 0)), m.MIN_CONFIDENCE)

    def test_refusee_si_un_controle_ou_la_longueur_echoue(self):
        for cas in (dict(ok=3, total=4, calls=(3, 0)), dict(ok=4, total=4, calls=(1, 0)), dict(ok=4, total=4, calls=(3, 2)),
                    dict(ok=4, total=4, calls=(3, 0), length=0.5), dict(ok=0, total=0, calls=(3, 0))):
            self.assertLess(m.confidence(0.75, 0.3, **cas), m.MIN_CONFIDENCE, cas)

    def test_jumelles_penalisees(self):
        self.assertLess(m.confidence(1.0, 0.0, 4, 4), m.MIN_CONFIDENCE)
        self.assertEqual(m.confidence(1.0, None, 4, 4), 1.0)


class Lectures(unittest.TestCase):
    def test_texture_en_r6_ou_r8(self):
        for arg in (6, 8):
            code = [bl(-0x1000), mr(29, arg), lwz(11, 29, 28), lwz(11, 29, 32), lwz(11, 29, 40), BLR]
            self.assertEqual(m.texture_argument(code), arg)

    def test_texture_perdue_apres_un_appel(self):
        self.assertIsNone(m.texture_argument([addi(1, 1, -96), addi(11, 0, 0), addi(12, 0, 0), bl(0x100), lwz(11, 6, 28), lwz(11, 6, 32), lwz(11, 6, 40)]))

    def test_bloc_des_constantes_en_fentes(self):       # addi r11,r4,0x48 ; slwi r11,r11,4
        self.assertEqual(m.constant_index_base([addi(11, 4, 0x48), slwi4(11, 11)]), {16: 0x480})

    def test_bloc_des_constantes_en_octets(self):       # mulli r11,r4,24 ; add r11,r11,r3 ; addi r11,r11,0x400
        self.assertEqual(m.constant_index_base([d_form(7, 11, 4, 24), add(11, 11, 3), addi(11, 11, 0x400)]), {24: 0x400})

    def test_bloc_des_constantes_absent(self):
        self.assertEqual(m.constant_index_base([addi(11, 5, 0x48), slwi4(11, 11), addi(3, 3, 0x400)]), {})

    def test_bloc_vote_par_deux_fonctions(self):
        code = [d_form(7, 11, 4, 24), add(11, 11, 3), addi(11, 11, 0x400)] + [BLR] * 40 + [addi(11, 4, 0x70), slwi4(11, 11)] + [BLR] * 40
        roles = {"SetTexture": {"addr": BASE, "confidence": 0.6}, "SetVertexShaderConstantF": {"addr": BASE + 4 * 43, "confidence": 0.6}}
        self.assertEqual(m.constant_block(FausseImage(code), roles, {}), (0x400, "SetTexture+SetVertexShaderConstantF"))
        del roles["SetTexture"]                         # une seule lecture incertaine ne prouve rien
        self.assertIsNone(m.constant_block(FausseImage(code), roles, {}))



class Banc(unittest.TestCase):
    def test_compte_roles(self):
        """Une adresse fausse au-dessus du seuil est un faux, en dessous un manque ; la confiance n'est donnée que pour la bonne adresse."""
        trouves = {"Clear": (1, .9), "Swap": (2, .9), "Resolve": (3, .5), "Draw": (9, .5)}
        self.assertEqual(d3d_bench.compte_roles(trouves, {"Clear": 1, "Swap": 7, "Resolve": 3, "Draw": 4, "Lock": 5}, .85),
                         (1, [("Swap", .9)], [("Resolve", .5), ("Draw", None), ("Lock", None)]))


class Experimentale(unittest.TestCase):
    """familles_experimentales : la XDK de la famille OU sa disposition du peripherique."""
    SIGS = m.load_signatures(m.SIGDIR, [])

    def test_meme_xdk(self):
        self.assertIn("fusion-21256", m.familles_experimentales(self.SIGS, 21256, None))

    def test_meme_disposition_xdk_anterieure(self):
        self.assertIn("fusion-21256", m.familles_experimentales(self.SIGS, 20353, 13072))

    def test_autre_disposition(self):
        for vs in (12416, 12688, 12872, None):
            self.assertEqual(m.familles_experimentales(self.SIGS, 11775, vs), set())


class Cadence(unittest.TestCase):
    """present_interval_offset : la suite lwz puis cmplwi 0, 1, 2 donne le champ ; la plus proche de Swap l'emporte."""

    @staticmethod
    def emetteur(decalage, registre=11):
        mots = [lwz(registre, 31, decalage)]
        for k in range(3):
            mots += [d_form(10, 6 << 2, registre, k), 16 << 26 | 12 << 21 | 8]     # cmplwi cr6,rX,k ; bc
        return mots

    def lire(self, mots, pres=0):
        class Image:
            text_words = mots + [0] * 8

            @staticmethod
            def addr_of(i):
                return 0x82000000 + 4 * i
        return m.present_interval_offset(Image, 0x82000000 + 4 * pres)

    def test_un_seul(self):
        self.assertEqual(self.lire([0] * 3 + self.emetteur(13572)), 13572)

    def test_le_plus_proche_de_swap(self):
        mots = self.emetteur(17328) + [0] * 200 + self.emetteur(14000, 9)
        self.assertEqual(self.lire(mots, pres=len(mots)), 14000)

    def test_absent(self):
        self.assertIsNone(self.lire(self.emetteur(13572)[:5]))


if __name__ == "__main__":
    unittest.main()
