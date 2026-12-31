"""Blocs de constantes (256 octets) lus par un shader (ngpu_core/src/constant_extent.h), sur du SPIR-V produit par le DXC du dépôt."""
import os
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = shutil.which("clang++") or shutil.which("g++")
DXC_DIR = os.path.join(ROOT, "ngpu_core", "translator", "thirdparty", "dxc-bin")
DXC = os.path.join(DXC_DIR, "bin", "x64", "dxc-linux")

MAIN = r"""
#include <cstdio>
#include <vector>
#include "constant_extent.h"
int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    std::FILE* f = std::fopen(argv[i], "rb");
    std::vector<uint32_t> words(1 << 20);
    words.resize(f ? std::fread(words.data(), 4, words.size(), f) : 0);
    if (f) std::fclose(f);
    const auto e = native_gpu::ReadConstantExtent(words.data(), words.size());
    std::printf("%u %u\n", e.blocks[0], e.blocks[1]);
  }
}
"""

# Mêmes formes que les macros de XenosRecomp (shader_recompiler.cpp, shader_common.h).
HEADER = r"""
struct PushConstants { uint64_t VertexShaderConstants; uint64_t PixelShaderConstants; uint64_t SharedConstants; };
[[vk::push_constant]] ConstantBuffer<PushConstants> g_PushConstants;
#define VS(offset) vk::RawBufferLoad<float4>(g_PushConstants.VertexShaderConstants + offset, 0x10)
#define PS(offset) vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + offset, 0x10)
#define xr_crel(i) vk::RawBufferLoad<float4>(g_PushConstants.VertexShaderConstants + uint(clamp(i, 0, 255)) * 16, 0x10)
#define g_Array(INDEX) select((INDEX) < 200, vk::RawBufferLoad<float4>(g_PushConstants.VertexShaderConstants + (56 + min(INDEX, 199)) * 16, 0x10), 0.0)
#define g_Shared vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + 2000)
"""

# nom : (corps de main, masque sommets, masque pixels)
CASES = {
    "fixe": ("return p * VS(0) + VS(160) + VS(32) * PS(48) + VS(160);", 1, 1),
    "branche": ("float4 r = p; [branch] if (i > 3) r += VS(640) * g_Shared; [loop] for (int k = 0; k < i; ++k) r += VS(16); return r;", 0b101, 0),
    "dernier": ("return VS(4080) + p;", 0x8000, 0),
    "espacee": ("return VS(0) * VS(4032) + PS(256) + PS(4080);", 0x8001, 0x8002),
    "aucune": ("return p * g_Shared;", 0, 0),
    "relatif": ("return p * VS(0) + xr_crel(i) + PS(16);", 0xFFFF, 1),
    "tableau": ("return p + g_Array(i);", 0xFFFF, 0),
    "choisie": ("return vk::RawBufferLoad<float4>(i > 0 ? g_PushConstants.VertexShaderConstants : g_PushConstants.PixelShaderConstants, 0x10);", 0xFFFF, 0xFFFF),
}


def literal_collision():
    """Module assemblé à la main : variable des constantes = %7, comme le littéral « classe Function » d'une variable locale, et un cas
    de switch qui vaut aussi 7. Vu sur les shaders de Crackdown : sans écarter les littéraux, les deux bancs restaient entiers."""
    words = [0x07230203, 0x00010000, 0, 32, 0]

    def op(code, *operands):
        words.extend([(len(operands) + 1) << 16 | code, *operands])

    op(21, 1, 32, 0)          # %1 = int
    op(21, 2, 64, 0)          # %2 = ulong
    op(22, 3, 32)             # %3 = float
    op(23, 4, 3, 4)           # %4 = v4float
    op(32, 5, 5349, 4)        # %5 = pointeur physique vers v4float
    op(43, 1, 6, 0)           # %6 = 0
    op(43, 2, 8, 32)          # %8 = 32
    op(59, 9, 7, 9)           # %7 = variable PushConstant
    op(54, 10, 11, 0, 12)     # OpFunction
    op(248, 13)               # OpLabel
    op(59, 14, 15, 7)         # variable locale, classe Function (7)
    op(65, 16, 17, 7, 6)      # adresse du membre 0
    op(61, 2, 18, 17)         # base
    op(128, 2, 19, 18, 8)     # base + 32
    op(124, 5, 20, 19)        # pointeur
    op(61, 4, 21, 20, 2, 16)  # lecture, Aligned 16
    op(251, 6, 22, 7, 22)     # switch : cas 7
    op(248, 22)
    op(253)
    op(56)
    return struct.pack(f"<{len(words)}I", *words)


@unittest.skipUnless(CXX and os.access(DXC, os.X_OK), "compilateur C++ ou DXC absent")
class ConstantExtent(unittest.TestCase):
    def test_constant_extent(self):
        with tempfile.TemporaryDirectory() as t:
            source, exe = os.path.join(t, "extent.cpp"), os.path.join(t, "extent")
            with open(source, "w", encoding="utf-8") as f:
                f.write(MAIN)
            r = subprocess.run([CXX, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "ngpu_core", "src"),
                                source, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            env = dict(os.environ, LD_LIBRARY_PATH=os.path.join(DXC_DIR, "lib", "x64"))
            binaries = []
            for name, (body, _, _) in CASES.items():
                hlsl, spv = os.path.join(t, name + ".hlsl"), os.path.join(t, name + ".spv")
                with open(hlsl, "w", encoding="utf-8") as f:
                    f.write(HEADER + "float4 main(float4 p : POSITION, int i : COLOR0) : SV_Position { " + body + " }\n")
                r = subprocess.run([DXC, "-T", "vs_6_0", "-E", "main", "-HV", "2021", "-all-resources-bound", "-spirv",
                                    "-fvk-use-dx-layout", hlsl, "-Fo", spv], capture_output=True, text=True, env=env)
                self.assertEqual(r.returncode, 0, name + "\n" + r.stderr[-3000:])
                binaries.append(spv)
            collision = os.path.join(t, "litteraux.spv")
            with open(collision, "wb") as f:
                f.write(literal_collision())
            r = subprocess.run([exe, *binaries, collision, os.devnull], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            found = dict(zip([*CASES, "litteraux", "vide"], r.stdout.splitlines()))
            expected = {name: f"{vertex} {pixel}" for name, (_, vertex, pixel) in CASES.items()}
            self.assertEqual(found, {**expected, "litteraux": "1 0", "vide": "65535 65535"})


if __name__ == "__main__":
    unittest.main()
