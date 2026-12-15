"""XenosRecomp : un bloc exec qui sort du microcode du conteneur est écarté (code retour 2, cause lisible) au lieu de lire
au-delà du tampon (HLSL arbitraire, `unknown type name 'r1'` côté dxc : Trials Fusion PS 33753D4E…, exec jusqu'à l'instruction 138
pour 59). Conteneur synthétique (même disposition que BuildContainer, games/_generic/native/pm4_reader.cpp). Ignoré sans binaire construit."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
XR_DIR = os.path.join(ROOT, "xenosrecomp")
XR = os.environ.get("XD_XENOSRECOMP", os.path.join(XR_DIR, "build", "XenosRecomp", "XenosRecomp"))
COMMON = os.path.join(XR_DIR, "XenosRecomp", "shader_common.h")
LIB = os.path.join(XR_DIR, "thirdparty", "dxc-bin", "lib", "x64")


def conteneur_ps(instructions):
    """Pixel shader : un triplet de contrôle (exec_end adresse 1, `count` d'après les arguments) puis `instructions` ALU nulles."""
    count, n_alu = instructions
    cf0 = 1 | (count << 12) | (0 << 16) | (2 << 44)   # exec_end, adresse 1, séquence 0 (ALU)
    ucode = struct.pack(">3I", cf0 & 0xFFFFFFFF, cf0 >> 32, 0) + bytes(12 * n_alu)
    shader = [0, len(ucode), 0, 0xFF00, 0, 16 << 5, 0, 1] + [k | (5 << 4) | (k << 8) for k in range(16)]
    virtuel = 0x24 + 4 * len(shader)
    mots = [0x102A1100, virtuel, len(ucode), 0x24, 0, 0, 0x24, 0, 0] + shader
    return struct.pack(f">{len(mots)}I", *mots) + ucode


@unittest.skipUnless(os.path.isfile(XR), "XenosRecomp non construit (tools/build_xenosrecomp.sh)")
class MicrocodeTronque(unittest.TestCase):
    def lancer(self, contenu):
        with tempfile.TemporaryDirectory() as t:
            e, s = os.path.join(t, "in.bin"), os.path.join(t, "out.hlsl")
            with open(e, "wb") as f:
                f.write(contenu)
            env = dict(os.environ, LD_LIBRARY_PATH=LIB + ":" + os.environ.get("LD_LIBRARY_PATH", ""))
            r = subprocess.run([XR, e, s, COMMON], capture_output=True, text=True, env=env, timeout=60)
            return r, os.path.isfile(s)

    def test_exec_dans_le_microcode(self):
        r, ecrit = self.lancer(conteneur_ps((1, 1)))   # adresse 1 + 1 instruction <= 2 triplets
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(ecrit)

    def test_exec_hors_du_microcode(self):
        r, ecrit = self.lancer(conteneur_ps((6, 1)))   # adresse 1 + 6 instructions > 2 triplets
        self.assertEqual(r.returncode, 2)
        self.assertIn("microcode tronque", r.stderr)
        self.assertFalse(ecrit)


if __name__ == "__main__":
    unittest.main()
