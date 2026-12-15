# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/recipe_profiles.py : crochet SubmitSegment (compteur de segments en vol remis à zéro par le GPU nul), sans donnée de jeu."""
import os
import sys
import tempfile
import unittest

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(RACINE, "tools"))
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
        self.assertIn("REX_HOOK_RAW(sub_00002200)", ligne[0])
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


if __name__ == "__main__":
    unittest.main()
