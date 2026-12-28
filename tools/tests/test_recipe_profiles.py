# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/recipe_profiles.py : crochet SubmitSegment (compteur de segments en vol remis à zéro par le GPU nul), sans donnée de jeu."""
import os
import sys
import tempfile
import unittest

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(RACINE, "tools"))
import d3d_match  # noqa: E402
import recipe_profiles  # noqa: E402

ROLES = {"BeginVertices": 0x1000, "EndVertices": 0x1100, "DrawVertices": 0x1200, "DrawIndexedVertices": 0x1300, "Clear": 0x1400,
         "BeginTiling": 0x1500, "Resolve": 0x1600, "Swap": 0x1700, "CreateVertexShader": 0x1800, "CreatePixelShader": 0x1900,
         "CreateVertexShaderInner": 0x1A00, "CreatePixelShaderInner": 0x1B00, "SetVertexShader": 0x1C00, "SetPixelShader": 0x1D00,
         "VblankHandler": 0x1E00, "WaitFence": 0x1F00, "WaitDrain": 0x2000, "WaitSecond": 0x2100, "SubmitSegment": 0x2200}


def rapport(retirer=(), confiance=1.0, decalage=10872):
    roles = {k: {"addr": f"0x{v:08X}", "confidence": confiance, "family": "x"} for k, v in ROLES.items() if k not in retirer}
    offsets = {"fence_ptr": 10768, "fence_value": 10780, "drain_ptr_word": 60, "second_word": 4}
    if decalage is not None:
        offsets["pending_segments"] = decalage
    lay = {"fetch_constants": 1152, "vertex_constants": 1920, "pixel_constants": 6016, "vertex_bool_constants": 10112,
           "pixel_bool_constants": 10128, "index_buffer": 12156, "pixel_shader": 12412, "vertex_shader": 12416,
           "register_groups": [1, 2, 3, 4, 5, 6, 7]}
    return {"roles": roles, "offsets": offsets, "layout": lay, "optional_missing": []}


def genere(rep):
    with tempfile.TemporaryDirectory() as d:
        recipe_profiles.gen_generic_profile(rep, d, "/tmp/manquants")
        def lire(n):
            with open(os.path.join(d, n)) as f:
                return f.read()
        return lire("d3d_profile.generated.h"), lire("d3d_nullgpu_hooks.generated.inc")


class SubmitSegment(unittest.TestCase):
    def test_crochet_remet_le_compteur_a_zero(self):
        h, inc = genere(rapport())
        self.assertIn("kNull_pending_segments = 0x2A78u", h)
        ligne = [l for l in inc.splitlines() if l.endswith("// SubmitSegment")]
        self.assertEqual(len(ligne), 1)
        self.assertIn("RT_HOOK_RAW(sub_00002200)", ligne[0])
        self.assertLess(ligne[0].index("__imp__sub_00002200"), ligne[0].index("kNull_pending_segments"))   # après la fonction d'origine
        self.assertIn("!XdFrontPm4Mode()", ligne[0])

    def test_sans_role_pas_de_crochet(self):
        _, inc = genere(rapport(retirer=("SubmitSegment",)))
        self.assertNotIn("SubmitSegment", inc)

    def test_faible_confiance_pas_de_crochet(self):
        r = rapport()
        r["roles"]["SubmitSegment"]["confidence"] = 0.4
        self.assertNotIn("SubmitSegment", genere(r)[1])

    def test_sans_decalage_pas_de_crochet(self):
        h, inc = genere(rapport(decalage=None))
        self.assertNotIn("pending_segments", h)
        self.assertNotIn("SubmitSegment", inc)


class TuilesPredites(unittest.TestCase):
    def test_masque_de_predication(self):
        """Tuile en cours : seulement si SetPredication et son champ sont retrouvés avec confiance."""
        r = rapport()
        self.assertIn("kTilePredicateOffset = 0u;", genere(r)[0])
        r["offsets"]["tile_predicate"] = 12428
        self.assertIn("kTilePredicateOffset = 0u;", genere(r)[0])
        for confiance, attendu in ((0.4, 0), (1.0, 12428)):
            r["roles"]["SetPredication"] = {"addr": "0x00002300", "confidence": confiance, "family": "x"}
            self.assertIn(f"kTilePredicateOffset = {attendu}u;", genere(r)[0])


def mr(rd, rs):
    return 31 << 26 | rs << 21 | rd << 16 | rs << 11 | 444 << 1


class DessinIndexe(unittest.TestCase):
    """Sommet de base retiré par l'éditeur de liens (Kinect Adventures!) : le prologue de la fonction ne sauve jamais r7."""
    def test_disposition_lue_dans_le_prologue(self):
        self.assertTrue(d3d_match.indexed_draw_has_base([mr(18, 4), mr(31, 3), mr(17, 5), mr(21, 6), mr(19, 7)]))
        self.assertFalse(d3d_match.indexed_draw_has_base([mr(18, 4), mr(31, 3), mr(21, 5), mr(19, 6)]))
        self.assertTrue(d3d_match.indexed_draw_has_base([mr(31, 3)]))   # prologue inconnu : disposition publique

    def test_constante_du_profil(self):
        self.assertIn("kDraw_indexed_base_arg = true;", genere(rapport())[0])
        self.assertIn("kDraw_indexed_base_arg = false;", genere({**rapport(), "draw_indexed_base_arg": False})[0])


class DecodeurVideo(unittest.TestCase):
    """Vidéos CRI Mana : la réparation passe avant le décodage, et seulement si la fonction est retrouvée avec confiance."""
    def rapport_cri(self, confiance):
        r = rapport()
        r["roles"]["CriMvDecodeFrame"] = {"addr": "0x00002300", "confidence": confiance, "family": "x"}
        return r

    def test_reparation_avant_le_decodage(self):
        ligne = [l for l in genere(self.rapport_cri(1.0))[1].splitlines() if l.endswith("// CriMvDecodeFrame")]
        self.assertEqual(len(ligne), 1)
        self.assertLess(ligne[0].index("XdFrontBeforeVideoDecode"), ligne[0].index("__imp__sub_00002300"))

    def test_autre_jeu_pas_de_crochet(self):
        self.assertNotIn("CriMvDecodeFrame", genere(self.rapport_cri(0.43))[1])


class RequetesOcclusion(unittest.TestCase):
    """D3DQuery::Issue : la réponse est écrite après l'émission (la fonction du jeu pose d'abord le marqueur « pas prêt »)."""
    def test_reponse_apres_l_emission(self):
        r = rapport()
        r["roles"]["QueryIssue"] = {"addr": "0x00002400", "confidence": 1.0, "family": "x"}
        ligne = [l for l in genere(r)[1].splitlines() if l.endswith("// QueryIssue")]
        self.assertEqual(len(ligne), 1)
        self.assertLess(ligne[0].index("flags = ctx.r4.u32"), ligne[0].index("__imp__sub_00002400"))
        self.assertLess(ligne[0].index("__imp__sub_00002400"), ligne[0].index("XdFrontOnQueryIssued(base"))


if __name__ == "__main__":
    unittest.main()
