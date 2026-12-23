# SPDX-License-Identifier: GPL-3.0-or-later
"""Moteur de recettes : identification d'une image sans l'extraire en entier, décision de reconstruire, caches abîmés, nettoyage."""
import inspect
import json
import os
import subprocess
import sys
import threading
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
import recipe_build as rb  # noqa: E402
import recipe_util  # noqa: E402
import test_library_formats as tf  # noqa: E402

DIGEST = "ab" * 32


class Case(tf.TmpCase):
    def setUp(self):
        super().setUp()
        self.home = os.path.join(self.tmp, "xenondash")
        for p in (mock.patch.dict(os.environ, {"XDG_DATA_HOME": self.tmp}), mock.patch.object(rb, "log", lambda m: None),
                  mock.patch.object(recipe_util, "log", lambda m: None),
                  mock.patch.object(rb, "decode_image", lambda xex, work: (xex, DIGEST)),
                  mock.patch.object(rb, "runtime_id", lambda: ("cg", "rt")), mock.patch.object(rb, "xenosrecomp_id", lambda: "xr")):
            p.start()
            self.addCleanup(p.stop)
        self.iso = os.path.join(self.tmp, "jeu.iso")
        with open(self.iso, "wb") as o:
            tf.write_xdvdfs(o, {"Default.xex": tf.xex_factice(), "data/gros.bin": 3 << 20, "data/annexe.xex": 0x30})

    def identified(self):
        b = rb.Build(self.iso)
        b.do_identify()
        return b

    def built(self):
        """Construction complète simulée (sans compilateur) : image extraite, exécutable, build.ok."""
        b = self.identified()
        steps = {n: mock.patch.object(rb.Build, n, lambda s, prog: None) for n in ("do_prepare", "do_scaffold", "do_codegen", "do_shaders")}

        def compile_(s, prog):
            os.makedirs(os.path.join(s.cache, "bin"), exist_ok=True)
            tf.wfile(os.path.join(s.cache, "bin", s.recipe["codegen"]["project"]), b"x")
        with mock.patch.object(rb.Build, "do_compile", compile_), steps["do_prepare"], steps["do_scaffold"], steps["do_codegen"], steps["do_shaders"]:
            rb.Build(self.iso).run()
        return b


class ShadersDuringCodegen(Case):
    """Les shaders se traduisent pendant le codegen : même résultat que l'un après l'autre, erreurs et durées comprises."""

    def run_build(self, codegen, shaders):
        order = []
        none = lambda s, prog: None
        with (mock.patch.object(rb.Build, "do_prepare", none), mock.patch.object(rb.Build, "do_scaffold", none),
              mock.patch.object(rb.Build, "do_codegen", lambda s, prog: codegen(prog, order)),
              mock.patch.object(rb.Build, "do_shaders", lambda s, prog: shaders(prog, order)),
              mock.patch.object(rb.Build, "do_compile", lambda s, prog: order.append("compile"))):
            b = rb.Build(self.iso)
            try:
                b.run()
            except rb.RecipeError as e:
                return b, order, str(e)
        return b, order, ""

    def test_already_low_priority(self):
        """Construction lancée sous nice 15 : Linux refuse de remonter à 10, l'étape doit garder sa priorité et réussir."""
        code = ("import os, recipe_util as u\n"
                "n = []\n"
                "a = u.Ahead('shaders', lambda prog: n.append(os.getpriority(os.PRIO_PROCESS, 0)))\n"
                "a.thread.join()\n"
                "print(n, a.error)")
        tools = os.path.dirname(HERE)
        for nice, want in ((0, 10), (15, 15)):
            start = os.getpriority(os.PRIO_PROCESS, 0)
            r = subprocess.run([sys.executable, "-c", "import os; os.nice(%d)\n%s" % (nice, code)], cwd=tools, capture_output=True, text=True)
            self.assertEqual(r.stdout.strip(), "[%d] None" % max(want, min(19, start + nice)), r.stderr)

    def test_overlap_then_compile(self):
        started = threading.Event()

        def codegen(prog, order):
            self.assertTrue(started.wait(10))      # sans recouvrement, jamais leve
            order.append("codegen")

        def shaders(prog, order):
            started.set()
            prog.update(message="traduction")
            prog.sub(0.5)
            order.append("shaders")
        b, order, err = self.run_build(codegen, shaders)
        self.assertEqual((err, order[-1], sorted(order)), ("", "compile", ["codegen", "compile", "shaders"]))
        self.assertIn("shaders", b.t)

    def test_shader_failure_stops_before_compile(self):
        def shaders(prog, order):
            raise rb.RecipeError("traduction en echec")
        b, order, err = self.run_build(lambda prog, order: order.append("codegen"), shaders)
        self.assertEqual((order, err), (["codegen"], "traduction en echec"))
        with open(os.path.join(b.cache, "progress.json")) as f:
            self.assertIn("traduction en echec", json.load(f)["error"])

    def test_codegen_failure_is_the_one_reported(self):
        def codegen(prog, order):
            raise rb.RecipeError("codegen en echec")
        _, order, err = self.run_build(codegen, lambda prog, order: order.append("shaders"))
        self.assertEqual(err, "codegen en echec")
        self.assertNotIn("compile", order)


class Source(Case):
    def test_identify_reads_only_default_xex(self):
        b = self.identified()
        self.assertEqual((b.info["title_id"], b.image), ("41420001", self.iso))
        self.assertEqual(sorted(os.listdir(b.game_dir)), [".extracting", "Default.xex", "default.xex"])
        self.assertFalse(rb.launch_info(b)["built"])

    def test_report_without_extraction(self):
        rep = {"xdk": "", "libs": [], "roles": {}, "missing": [], "weak": [], "offsets": {}, "supported": True}
        with mock.patch.object(rb, "analyze_xex", lambda xex, image: rep):
            info = rb.identify_report(self.iso)
        self.assertEqual(info["extra_modules"], ["data/annexe.xex"])
        self.assertFalse(os.path.exists(os.path.join(self.identified().game_dir, "data")))

    def test_build_extracts_with_progress(self):
        self.built()
        b = self.identified()
        self.assertIsNone(b.image)
        self.assertEqual(os.path.getsize(os.path.join(b.game_dir, "data", "gros.bin")), 3 << 20)
        self.assertTrue(rb.launch_info(b)["built"])
        with open(os.path.join(b.cache, "progress.json")) as f:
            self.assertTrue(json.load(f)["done"])

    def test_lost_extraction(self):
        """Image extraite supprimée à la main : le jeu n'est plus lançable tant qu'une construction ne l'a pas refaite."""
        b = self.built()
        rb.shutil.rmtree(b.game_dir)
        self.assertFalse(self.identified().ok())
        self.built()
        self.assertTrue(self.identified().ok())

    def test_unreadable_source(self):
        p = os.path.join(self.tmp, "x.iso")
        tf.wfile(p, b"rien")
        with self.assertRaises(rb.RecipeError):
            rb.resolve_source(p, os.path.join(self.home, "sources"))


class UpToDate(Case):
    def test_missed_shaders(self):
        b = self.built()
        self.assertTrue(b.cache and self.identified().ok())
        missing = os.path.join(self.home, "games", "41420001", "missing_shaders")
        os.makedirs(missing)
        tf.wfile(os.path.join(missing, "1_ps.bin"), b"x")
        self.assertFalse(self.identified().ok())
        # shaders retraduits, puis compilation interrompue : l'exécutable ne les contient toujours pas
        os.makedirs(os.path.join(b.cache, "shaders"))
        rb.write_json(os.path.join(b.cache, "shaders", "info.json"), {"missing_added": 1})
        self.assertFalse(self.identified().ok())
        self.built()
        self.assertTrue(self.identified().ok())

    def test_missing_executable(self):
        b = self.built()
        os.remove(os.path.join(b.cache, "bin", "xdgame"))
        self.assertFalse(self.identified().ok())

    def test_truncated_analysis_cache(self):
        path = rb.analysis_cache_path(DIGEST)
        os.makedirs(os.path.dirname(path))
        tf.wfile(path, b'{"xdk": "1')
        with mock.patch.object(rb.d3d_match, "Image"), mock.patch.object(rb.d3d_match, "analyze", lambda i, s: {"_raw": 1, "xdk": "2"}), \
                mock.patch.object(rb, "sha256_file", lambda p: DIGEST):
            self.assertEqual(rb.analyze_xex(self.iso, self.iso)["xdk"], "2")
        self.assertEqual(rb.read_json(path)["xdk"], "2")


class Clean(Case):
    def test_title_id_required(self):
        os.makedirs(os.path.join(self.home, "games", "41420001"))
        for bad in ("", "..", "4142000", "sources"):
            with self.subTest(bad=bad), self.assertRaises(rb.RecipeError):
                rb.clean(bad)
        self.assertTrue(os.path.isdir(os.path.join(self.home, "games", "41420001")))

    def test_extracted_image(self):
        b = self.built()
        rb.clean("41420001")
        self.assertFalse(os.path.exists(b.cache))
        self.assertTrue(os.path.isdir(b.game_dir))
        self.built()
        rb.clean("41420001", everything=True)
        self.assertFalse(os.path.exists(b.game_dir))
        self.assertTrue(os.path.isfile(self.iso))

    def test_interrupted_extraction(self):
        def cut(image, out, progress):
            os.makedirs(os.path.join(out, "data"))
            raise rb.RecipeError("disque plein")
        with mock.patch.object(rb, "extract_source", cut), mock.patch.object(rb.Build, "do_prepare", lambda s, prog: None), \
                self.assertRaises((rb.RecipeError, SystemExit)):
            rb.Build(self.iso).run()
        d = self.identified().game_dir
        self.assertTrue(os.path.isdir(os.path.join(d, "data")))
        rb.clean("41420001", everything=True)
        self.assertFalse(os.path.exists(d))

    def test_user_folder_kept(self):
        d = os.path.join(self.tmp, "Jeu")
        os.makedirs(d)
        tf.wfile(os.path.join(d, "default.xex"), tf.xex_factice())
        self.iso = d
        self.built()
        rb.clean("41420001", everything=True)
        self.assertTrue(os.path.isfile(os.path.join(d, "default.xex")))


class CodegenOnce(unittest.TestCase):
    """do_codegen a déjà généré le code : la construction du jeu ne doit pas refaire une passe avant de compiler."""

    def test_build_does_not_rerun_codegen(self):
        tpl = os.path.join(rb.ROOT, "runtime", "resources", "templates", "init", "runtime_cmake.inja")
        with open(tpl, encoding="utf-8") as f:
            text = f.read()
        self.assertIn('option(RUNTIME_CODEGEN_IN_BUILD "Run codegen from the build when its inputs change" ON)', text)
        guard = text.index("if(RUNTIME_CODEGEN_IN_BUILD)")
        self.assertLess(guard, text.index("add_custom_command("))
        self.assertIn("else()\n    add_custom_target({{ names.original }}_codegen)\nendif()", text[guard:])
        self.assertIn('"-DRUNTIME_CODEGEN_IN_BUILD=OFF"', inspect.getsource(rb.Build.do_compile))


if __name__ == "__main__":
    unittest.main()
