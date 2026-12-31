"""Textures assemblées depuis des résolutions D3D vers des faces de cube, niveaux de mip, couches et tranches 3D : essai hors ligne du rendu natif
(ngpu_core/tools/compose), sans donnée de jeu. Lancé s'il est construit et à jour ; sinon ignoré, avec la commande."""
import os
import subprocess
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROGRAM = os.path.join(ROOT, "out", "ngpu_compose", "ngpu_compose")
SOURCES = ["ngpu_core/src/renderer.cpp", "ngpu_core/src/renderer.h", "ngpu_core/src/resolve_target.h", "ngpu_core/src/xenos_decode.h",
           "ngpu_core/translator/XenosRecomp/shader_common.h",
           "ngpu_core/tools/compose/compose.cpp"]
BUILD = "cmake -S ngpu_core -B out/ngpu_compose -G Ninja -DNGPU_BUILD_COMPOSE=ON && cmake --build out/ngpu_compose --target ngpu_compose"


class Compose(unittest.TestCase):
    def test_compose(self):
        if not os.path.exists(PROGRAM):
            self.skipTest("non construit : " + BUILD)
        built = os.path.getmtime(PROGRAM)
        if any(os.path.getmtime(os.path.join(ROOT, s)) > built for s in SOURCES):
            self.skipTest("périmé : " + BUILD)
        run = subprocess.run([PROGRAM], capture_output=True, text=True, timeout=100)
        if run.returncode == 2:
            self.skipTest("aucun périphérique Vulkan : " + run.stderr.strip())
        self.assertEqual(run.returncode, 0, run.stdout[-4000:] + run.stderr[-1000:])


if __name__ == "__main__":
    unittest.main()
