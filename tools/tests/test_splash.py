# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/splash/splash_model.h : étapes et temps restant de l'écran de lancement d'après le journal de session (banc C++ compilé ici)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = shutil.which("g++") or shutil.which("clang++")
# Entrée : « instant<TAB>ligne du journal » ; sortie : étapes (id état fait total), puis état global au dernier instant.
HARNESS = r"""
#include <iostream>
#include "splash_model.h"
int main() {
  splash::Model m;
  double now = 0;
  for (std::string line; std::getline(std::cin, line);) {
    const size_t tab = line.find('\t');
    now = std::stod(line.substr(0, tab));
    m.Feed(line.substr(tab + 1), now);
  }
  for (const auto& s : m.steps()) std::cout << "step " << s.id << ' ' << int(s.state) << ' ' << s.done << ' ' << s.total << '\n';
  std::cout << "done " << m.done() << "\nfailed " << m.failed() << "\nerror " << m.error() << "\nfraction " << m.Fraction(now)
            << "\nremaining " << m.Remaining(now) << "\nrate " << m.times.rate << '\n';
}
"""
PENDING, RUNNING, DONE, FAILED = "0", "1", "2", "3"


@unittest.skipUnless(CXX, "pas de compilateur C++")
class SplashModel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="xd-splash-")
        src = os.path.join(cls.tmp, "h.cpp")
        with open(src, "w") as f:
            f.write(HARNESS)
        cls.exe = os.path.join(cls.tmp, "h")
        subprocess.run([CXX, "-std=c++20", "-I", os.path.join(ROOT, "tools", "splash"), src, "-o", cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, True)

    def run_log(self, *lines):
        text = "".join(f"{t}\t{line}\n" for t, line in lines)
        out = subprocess.run([self.exe], input=text, capture_output=True, text=True, check=True).stdout.splitlines()
        steps = [tuple(o.split()[1:]) for o in out if o.startswith("step ")]
        return steps, dict((o.split(" ", 1) + [""])[:2] for o in out if not o.startswith("step "))

    def test_premier_lancement(self):
        steps, st = self.run_log(
            (0, "XenonDash : étape import"),
            (1, "[port] === extract ==="),
            (10, "[shaders] à générer : dash hud"),
            (10, "[shaders] dash : génération depuis /d/dash.xex…"),
            (20, "[shaders] traduction 100/259 (0 échec(s))"))
        self.assertEqual([s[0] for s in steps], ["import", "sh:dash", "sh:hud", "boot"])
        self.assertEqual(steps[0][1], DONE)
        self.assertEqual(steps[1], ("sh:dash", RUNNING, "100", "301"))
        # 201 shaders à 0,1 s (mesuré) puis le Guide et le démarrage
        self.assertGreater(float(st["remaining"]), 20)
        self.assertLess(float(st["remaining"]), 45)

    def test_lots_successifs_cumules(self):
        steps, _ = self.run_log(
            (0, "XenonDash : étape verification"),
            (0, "[shaders] à générer : dash"),
            (0, "[shaders] dash : génération depuis /d/dash.xex…"),
            (5, "[shaders] traduction 259/259 (0 échec(s))"),
            (6, "[shaders] traduction 1/1 (0 échec(s))"),
            (7, "[shaders] traduction 10/41 (0 échec(s))"))
        self.assertIn(("sh:dash", RUNNING, "270", "301"), steps)

    def test_rien_a_generer(self):
        steps, st = self.run_log(
            (0, "XenonDash : étape verification"),
            (1, "[shaders] à générer : "),
            (1, "[shaders] dash : déjà généré (300 fichiers)"),
            (1, "XenonDash : étape demarrage"))
        self.assertEqual([(s[0], s[1]) for s in steps], [("check", DONE), ("boot", RUNNING)])
        self.assertLess(float(st["remaining"]), 12)

    def test_premiere_image(self):
        _, st = self.run_log((0, "XenonDash : étape demarrage"), (8, "[ngpu] première image présentée (swapchain 1280x800)"))
        self.assertEqual((st["done"], st["failed"], st["fraction"]), ("1", "0", "1"))

    def test_echecs(self):
        _, st = self.run_log((0, "XenonDash : étape import"), (1, "[import] ÉCHEC : paquet illisible"),
                             (1, "Import en échec (voir ci-dessus)."))
        self.assertEqual((st["failed"], st["error"]), ("1", "paquet illisible"))
        _, st = self.run_log((0, "XenonDash : étape demarrage"), (3, "XenonDash : dash terminé par le signal 11 (SEGV) (code 139)"))
        self.assertEqual(st["failed"], "1")
        steps, st = self.run_log((0, "XenonDash : étape import"), (1, "[shaders] à générer : hud"),
                                 (1, "[shaders] hud : génération depuis /d/xam.xex…"), (2, "[shaders] ÉCHEC hud : outil absent"))
        self.assertIn(("sh:hud", FAILED, "0", "0"), steps)
        self.assertEqual(st["failed"], "0")  # l'import continue sans ces shaders


if __name__ == "__main__":
    unittest.main()
