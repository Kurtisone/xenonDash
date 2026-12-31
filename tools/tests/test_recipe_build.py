# SPDX-License-Identifier: GPL-3.0-or-later
"""Moteur de recettes : identification d'une image sans l'extraire en entier, décision de reconstruire, caches abîmés, nettoyage."""
import inspect
import json
import os
import struct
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


class Compact(Case):
    """`project/` rangé après la construction, rétabli pour la suivante."""

    def test_project_packed_then_restored_for_the_next_build(self):
        seen = []
        none = lambda s, prog: None

        def codegen(s, prog):
            seen.append(sorted(os.listdir(os.path.join(s.cache, "project"))) if os.path.isdir(os.path.join(s.cache, "project")) else None)
            os.makedirs(os.path.join(s.cache, "project"), exist_ok=True)
            tf.wfile(os.path.join(s.cache, "project", "gen.cpp"), b"x")

        def compile_(s, prog):
            os.makedirs(os.path.join(s.cache, "bin"), exist_ok=True)
            tf.wfile(os.path.join(s.cache, "bin", s.recipe["codegen"]["project"]), b"x")

        with mock.patch.object(rb.Build, "do_prepare", none), mock.patch.object(rb.Build, "do_scaffold", none), \
                mock.patch.object(rb.Build, "do_shaders", none), mock.patch.object(rb.Build, "do_codegen", codegen), \
                mock.patch.object(rb.Build, "do_compile", compile_):
            cache = rb.Build(self.iso).run()
            self.assertTrue(os.path.isfile(os.path.join(cache, "project.tar.gz")))
            self.assertFalse(os.path.exists(os.path.join(cache, "project")))
            b = rb.Build(self.iso)
            b.force = True
            b.run()
        self.assertEqual(seen, [None, ["gen.cpp"]])

    def test_only_the_last_prebuilt_library_stays(self):
        root = os.path.join(self.tmp, "pre")
        for n in ("ancien", "build-ancien", "actuel"):
            os.makedirs(os.path.join(root, n))
        tf.wfile(os.path.join(root, ".lock"), b"")
        rb.purge_prebuilt(root, "actuel")
        self.assertEqual(sorted(os.listdir(root)), [".lock", "actuel"])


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

    def test_ratings_for_console_parental_control(self):
        b = self.identified()
        self.assertEqual(rb.launch_info(b)["ratings"], "")     # en-tete sans classification
        with open(b.xex, "rb") as f:
            x = bytearray(f.read())
        ratings = bytes([8, 14] + [255] * 62)
        struct.pack_into(">I", x, 0x14, 2)
        struct.pack_into(">II", x, 0x20, 0x40310, 0x200)
        x[0x200:0x240] = ratings
        path = os.path.join(self.tmp, "classe.xex")
        with open(path, "wb") as f:
            f.write(x)
        self.assertEqual(rb.xex_header(path)["ratings"], ratings.hex())

    def test_report_without_extraction(self):
        rep = {"xdk": "", "libs": [], "roles": {}, "missing": [], "weak": [], "offsets": {}, "supported": True}
        with mock.patch.object(rb, "analyze_xex", lambda xex, image: rep):
            info = rb.identify_report(self.iso)
        self.assertEqual(info["extra_modules"], ["data/annexe.xex"])
        self.assertFalse(os.path.exists(os.path.join(self.identified().game_dir, "data")))

    def test_build_extracts_then_reads_the_image(self):
        """L'extraction ne dure que la construction : le jeu construit lit son image."""
        built = self.built()
        b = self.identified()
        self.assertEqual(sorted(os.listdir(b.game_dir)), [".extracting", "Default.xex", "default.xex"])
        self.assertEqual((b.package[0], b.image), (self.iso, self.iso))
        self.assertTrue(rb.launch_info(b)["built"])
        ok = rb.read_json(os.path.join(built.cache, "build.ok"))
        self.assertEqual(ok["data_root"], self.iso)
        with open(os.path.join(built.cache, "progress.json")) as f:
            self.assertTrue(json.load(f)["done"])

    def test_pruned_folder_given_as_source(self):
        """Le dossier elague n'est pas le jeu : donne comme source, il renvoie a l'image."""
        b = self.built()
        again = rb.resolve_source(b.game_dir, os.path.join(self.home, "sources"))
        self.assertEqual((again[0], again[3][0]), (b.game_dir, self.iso))

    def test_changed_or_moved_image(self):
        self.built()
        os.utime(self.iso, ns=(1, 1))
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


class Update(Case):
    """Mise à jour des outils : la version construite reste proposée (« Jouer sans recompiler »), avec les changements depuis."""

    def test_current_build_is_not_an_update(self):
        self.built()
        self.assertIsNone(rb.previous_build(self.identified()))

    def test_old_build_is_offered_and_survives_a_failed_rebuild(self):
        b = self.built()
        with mock.patch.object(rb, "runtime_id", lambda: ("cg2", "rt2")):    # nouvelle clé de cache
            new = self.identified()
            self.assertNotEqual(new.cache, b.cache)
            d, ok = rb.previous_build(new)
            self.assertEqual((d, ok["change"]), (b.cache, rb.change_level()))
            os.makedirs(new.cache)
            rb.purge_old_caches("41420001", new.key)    # début de la reconstruction : l'ancienne reste jouable
            self.assertTrue(os.path.isfile(os.path.join(b.cache, "bin", "xdgame")))
            tf.wfile(os.path.join(new.cache, "build.ok"), b"{}")
            rb.purge_old_caches("41420001", new.key, after_success=True)
            self.assertFalse(os.path.exists(b.cache))

    def test_changes(self):
        self.assertEqual(rb.changes_text(rb.change_level(), "fr"), "")
        for lang in ("fr", "en"):
            lines = rb.changes_text(0, lang).splitlines()
            self.assertTrue(lines and all(l.startswith("- ") for l in lines))
        self.assertGreaterEqual(rb.change_level(), rb.CHANGES_LIMIT)


class CpuLevel(Case):
    """Jeu compilé pour le processeur présent : FMA si elle existe, jamais d'exécutable v3 lancé ou proposé sur une machine v2."""

    def cpuinfo(self, flags):
        p = os.path.join(self.tmp, "cpuinfo")
        tf.wfile(p, f"processor\t: 0\nvmx flags\t: avx2 fma\nflags\t\t: {flags}\nbugs\t\t:\n".encode())
        return p

    def test_detection(self):
        v3 = "fpu sse4_2 xsave avx f16c movbe abm bmi1 avx2 bmi2 fma"
        self.assertEqual(rb.cpu_level(self.cpuinfo(v3)), "v3")
        for missing in ("fma", "avx2", "abm"):
            self.assertEqual(rb.cpu_level(self.cpuinfo(" ".join(f for f in v3.split() if f != missing))), "v2", missing)
        self.assertEqual(rb.cpu_level(os.path.join(self.tmp, "absent")), "v2")

    def test_every_level_has_flags(self):
        flags = rb.load_recipe()["build"]["arch_flags"]
        self.assertEqual(set(flags), {"v2", "v3"})
        self.assertIn("-ffp-contract=off", flags["v3"])    # sinon clang fusionne ce que la console arrondit deux fois

    def test_cache_from_another_processor(self):
        with mock.patch.object(rb, "cpu_level", lambda: "v3"):
            b = self.built()
            self.assertTrue(self.identified().ok())
        with mock.patch.object(rb, "cpu_level", lambda: "v2"):
            old = self.identified()
            self.assertEqual(old.cache, b.cache)           # même code généré : seule la compilation est refaite
            self.assertFalse(old.ok())
            self.assertIsNone(rb.previous_build(old))      # instruction illégale : pas proposé par « Jouer sans recompiler »
            self.built()
        with mock.patch.object(rb, "cpu_level", lambda: "v3"):
            new = self.identified()
            self.assertFalse(new.ok())
            self.assertEqual(rb.previous_build(new)[0], b.cache)    # l'inverse reste jouable


class Failure(unittest.TestCase):
    NINJA = "[1/3] Building CXX object a.o\n[2/3] Building CXX object b.o\n"

    def test_errors_before_tail(self):
        text = self.NINJA + "a.cpp:3:1: error: x\n" * 3 + "Recompiling shaders... 3%\rRecompiling shaders... 4%\n" + "\n".join(f"n{i}" for i in range(40))
        lines, n = recipe_util.log_excerpt(text)
        self.assertEqual((n, lines[0], lines[-1], len(lines)), (1, "a.cpp:3:1: error: x", "n39", 9))
        self.assertFalse([l for l in lines if "Recompiling" in l or "Building" in l])

    def test_signal_named(self):
        self.assertIn("SIGBUS", recipe_util.failure_text(["/x/XenosRecomp", "in"], -7, "Recompiling shaders... 12%\n"))
        self.assertEqual(recipe_util.exit_meaning(1, "a.cpp:1: error: x"), "")

    def test_compiler_killed(self):
        killed = self.NINJA + "FAILED: [code=255] c.o\n/usr/bin/clang++ -c c.cpp\nninja: build stopped\n"
        self.assertTrue(recipe_util.compiler_killed(killed))
        self.assertTrue(recipe_util.compiler_killed(killed + "clang++: error: unable to execute command: Killed\n"))
        self.assertFalse(recipe_util.compiler_killed(killed + "c.cpp:1:1: error: use of undeclared identifier\n"))
        self.assertFalse(recipe_util.compiler_killed(killed.replace("code=255", "code=1")))   # script en échec sans message : pas à refaire
        self.assertIn("interrompu", recipe_util.failure_text(["cmake"], 1, killed))

    def test_only_last_command(self):
        """Le journal est cumulé : l'erreur d'une construction précédente n'est pas celle-ci."""
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            lp = os.path.join(d, "l.log")
            tf.wfile(lp, b"vieux.cpp:1:1: error: ancienne\n")
            with self.assertRaises(recipe_util.RecipeError) as c:
                recipe_util.run_logged([sys.executable, "-c", "print('neuf.cpp:2:2: error: nouvelle'); raise SystemExit(3)"], lp)
        self.assertEqual((c.exception.details["exit_code"], c.exception.details["errors"]), (3, ["neuf.cpp:2:2: error: nouvelle"]))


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



class Empreintes(tf.TmpCase):
    def test_identite_du_traducteur(self):
        """Mode de traduction, en-tête commun et binaire (même à taille égale) : chacun change l'identité, donc retraduit."""
        binaire, commun = os.path.join(self.tmp, "XenosRecomp.bin"), os.path.join(self.tmp, "XenosRecomp", "shader_common.h")
        os.makedirs(os.path.dirname(commun))
        tf.wfile(binaire, b"aaaa")
        tf.wfile(commun, b"x")
        env = {k: v for k, v in os.environ.items() if k != "XD_NGPU_SHADERS"}
        with mock.patch.object(rb, "XENOSRECOMP", binaire), mock.patch.object(rb, "XENOSRECOMP_DIR", self.tmp), mock.patch.dict(os.environ, env, clear=True):
            vus = [rb.xenosrecomp_id()]
            self.assertEqual(rb.xenosrecomp_id(), vus[0])
            os.environ["XD_NGPU_SHADERS"] = "0"
            vus.append(rb.xenosrecomp_id())
            del os.environ["XD_NGPU_SHADERS"]
            tf.wfile(binaire, b"aaab")
            vus.append(rb.xenosrecomp_id())
            tf.wfile(commun, b"y")
            vus.append(rb.xenosrecomp_id())
        self.assertEqual(len(set(vus)), 4, vus)

    def test_modules_xam(self):
        """Modules XAM : XD_XAM_LIBS seul s'il est donné, sinon ce dépôt, sinon la copie principale ; rien sans libdash_xam.so."""
        sortie = os.path.join("dashboards", "2.0.13604.0", "out", "build", "linux-amd64-relwithdebinfo")
        principal, arbre = os.path.join(self.tmp, "depot"), os.path.join(self.tmp, "depot", ".claude", "worktrees", "essai")
        env = {k: v for k, v in os.environ.items() if k != "XD_XAM_LIBS"}
        for r in (principal, arbre):
            os.makedirs(os.path.join(r, sortie))
        with mock.patch.object(rb, "ROOT", arbre), mock.patch.dict(os.environ, env, clear=True):
            self.assertIsNone(rb.xam_libs_dir())
            tf.wfile(os.path.join(principal, sortie, "libdash_xam.so"), b"")
            self.assertEqual(rb.xam_libs_dir(), os.path.join(principal, sortie))
            tf.wfile(os.path.join(arbre, sortie, "libdash_xam.so"), b"")
            self.assertEqual(rb.xam_libs_dir(), os.path.join(arbre, sortie))
            os.environ["XD_XAM_LIBS"] = self.tmp        # donné mais vide : pas de repli silencieux
            self.assertIsNone(rb.xam_libs_dir())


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


class HostCommun(Case):
    def test_cle_independante_du_chemin_de_la_toolchain(self):
        embarque = "--sysroot=/mnt/x/toolchain/sysroot -no-canonical-prefixes --gcc-install-dir=/mnt/x/gcc/14 -march=x86-64-v3"
        self.assertEqual(rb.host_key("-march=x86-64-v3", True), rb.host_key(embarque, True))
        self.assertNotEqual(rb.host_key("-march=x86-64-v3", True), rb.host_key("-march=x86-64-v2", True))
        self.assertNotEqual(rb.host_key("-march=x86-64-v3", True), rb.host_key("-march=x86-64-v3", False))

    def test_check_ne_construit_rien(self):
        out = os.path.join(self.tmp, "host")
        with mock.patch.object(rb, "build_host", side_effect=AssertionError("construction")), self.assertRaises(rb.RecipeError):
            rb.ship_host(out, check=True)


class Ccache(tf.TmpCase):
    def test_appimage_paths_without_version(self):
        for v in ("v1", "v2"):
            for gcc in ("9", "14"):
                os.makedirs(os.path.join(self.tmp, "mnt-" + v, "toolchain/sysroot/usr/lib/gcc/x86_64-linux-gnu", gcc))
            root = os.path.join(self.tmp, "runtime-" + v)
            os.symlink(os.path.join(self.tmp, "mnt-" + v), root)
            env = {"CC": root + "/toolchain/bin/clang", "CXXFLAGS": f"--sysroot={root}/toolchain/sysroot"}
            with mock.patch.dict(os.environ, env, clear=True):
                link = recipe_util.stable_root(root)
                self.assertEqual(os.path.join(self.tmp, "build-root"), link)
                self.assertEqual(link + "/toolchain/bin/clang", os.environ["CC"])
                sr = link + "/toolchain/sysroot"
                self.assertEqual(f"--sysroot={sr} -no-canonical-prefixes --gcc-install-dir={sr}/usr/lib/gcc/x86_64-linux-gnu/14",
                                 os.environ["CXXFLAGS"])
            self.assertEqual(os.path.realpath(os.path.join(self.tmp, "mnt-" + v)), os.path.realpath(link))

    def test_preprocess_command(self):
        line = ("/x/ccache /t/clang++ -I/a -O2 -Winvalid-pch -Xclang -emit-pch -Xclang -include -Xclang /b/cmake_pch.hxx -x c++-header "
                "-MD -MT c.pch -MF c.pch.d -o c.pch -c /b/cmake_pch.hxx.cxx")
        self.assertEqual(["/t/clang++", "-I/a", "-O2", "-Winvalid-pch", "-Xclang", "-include", "-Xclang", "/b/cmake_pch.hxx",
                          "-E", "-P", "-dD", "-x", "c++", "/b/cmake_pch.hxx.cxx"], recipe_util.preprocess_command(line))

    def test_checkout_root_unchanged(self):
        self.assertEqual(self.tmp, recipe_util.stable_root(self.tmp))


if __name__ == "__main__":
    unittest.main()
