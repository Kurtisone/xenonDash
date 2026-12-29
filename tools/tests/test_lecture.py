# SPDX-License-Identifier: GPL-3.0-or-later
"""Lecture ciblée (tools/lecture.py) : plans C++/Python/Markdown/shell, cibles de `lis`, `cherche`, journaux, attentes ; échecs résumés par xd."""
import contextlib
import io
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RACINE = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import lecture  # noqa: E402

CPP = r'''#include <x>
namespace a::b {
struct Point { int x = 0; };
MACRO_SEULE(sub_1)
static int Un(int a) {  // } accolade en commentaire
  const char* s = "}{"; char c = '}';
  if (a) { return 1; }
  return 0;
}
#if X
void Deux(int a) {
#else
void Deux(long a) {
#endif
  auto f = [&] { return R"(} // " {)"; };
}
Classe::Classe() : a{1}, b(2) {
  a = 2;
}
RT_HOOK_RAW(__imp__Trois) {
  x(); }
}  // namespace
template <typename T>
T Modele<T>::Quatre() const {
  return {};
}
'''


def sortie(fn, *a, **k):
    f = io.StringIO()
    with contextlib.redirect_stdout(f):
        rc = fn(*a, **k)
    return rc, f.getvalue()


class Plans(unittest.TestCase):
    def test_cpp(self):
        p = {n: (d, f) for d, f, n, _ in lecture.plan("x.cpp", CPP)}
        self.assertEqual(p["struct Point"], (3, 3))
        self.assertEqual(p["Un"], (5, 9))
        self.assertEqual(p["Deux"][1], 16)
        self.assertEqual(p["Classe::Classe"], (17, 19))
        self.assertEqual(p["RT_HOOK_RAW(__imp__Trois)"], (20, 21))
        self.assertEqual([v for k, v in p.items() if k.endswith("Quatre")], [(23, 26)])

    def test_python_markdown_shell(self):
        self.assertEqual(lecture.plan("x.py", "import a\n\n@d\ndef f():\n  pass\n\nclass C:\n  def g(self):\n    pass\n"),
                         [(3, 5, "f", 0), (7, 9, "C", 0), (8, 9, "C.g", 1)])
        self.assertEqual(lecture.plan("x.md", "# T\n\n## A\nx\n```\n# non\n```\n## B\ny"), [(1, 9, "T", 0), (3, 7, "A", 1), (8, 9, "B", 1)])
        self.assertEqual(lecture.plan("x.sh", "a() {\n  b\n}\n"), [(1, 3, "a", 0)])


class Commandes(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.f = os.path.join(t.name, "x.cpp")
        self.log = os.path.join(t.name, "x.log")
        with open(self.f, "w") as f:
            f.write(CPP)

    def test_lis(self):
        rc, s = sortie(lecture.lis, [self.f + ":Un", ":18", ":1-2"], RACINE)
        self.assertEqual(rc, 0)
        self.assertIn(":5-9 Un\nstatic int Un(int a) {", s)
        self.assertIn(":17-19 Classe::Classe\n", s)
        self.assertTrue(s.endswith("#include <x>\nnamespace a::b {\n"))
        self.assertEqual(sortie(lecture.lis, [self.f + ":Absent"], RACINE)[0], 1)
        self.assertIn("4 lignes de plus", sortie(lecture.lis, [self.f + ":1-10"], RACINE, 6)[1] + sortie(lecture.lis, [self.f + ":Un"], RACINE, 1)[1])

    def test_cherche(self):
        rc, s = sortie(lecture.cherche, r"return 1\|a = 2", [self.f], RACINE)
        self.assertEqual(rc, 0)
        self.assertIn(" 7 [Un] if (a) { return 1; }", s)
        self.assertIn(" 18 [Classe::Classe] a = 2;", s)
        self.assertEqual(sortie(lecture.cherche, "absent_zz", [self.f], RACINE)[0], 1)

    def test_journal(self):
        with open(self.log, "w") as f:
            f.write("".join(f"[2026-12-23 10:00:0{i}.123] [info] [core] [t12] [nui] image {i}\n" for i in range(5)) + "autre\n")
        _, s = sortie(lecture.journal, self.log, "nui")
        self.assertEqual(s, "1 10:00:00 [nui] image 0  (x5, dernier 10:00:04 : [nui] image 4)\n5 lignes, 1 distinctes\n")

    def test_attend(self):
        def ecrit():
            time.sleep(0.2)
            with open(self.log, "w") as f:
                f.write("debut\nPRET 3\n")
        t = threading.Thread(target=ecrit)
        t.start()
        self.assertEqual(sortie(lecture.attend, self.log, r"PRET \d", maxi=5, pas=0.05)[0], 0)
        t.join()
        self.assertEqual(sortie(lecture.attend, self.log, "JAMAIS", maxi=0.1, pas=0.05)[0], 1)
        p = subprocess.Popen(["sleep", "0.1"])      # non recueilli : zombie, donc fini
        self.addCleanup(p.wait)
        self.assertEqual(sortie(lecture.attend, self.log, "JAMAIS", pid=p.pid, maxi=5, pas=0.05)[0], 3)


class Silence(unittest.TestCase):
    def xd(self, *a, **env):
        r = subprocess.run([sys.executable, "-B", os.path.join(TOOLS, "xd"), *a], capture_output=True, text=True, env=dict(os.environ, **env))
        return r.returncode, r.stdout

    def test_echec_resume(self):
        code = ("print('/usr/bin/c++ -Werror ' + 'x' * 9000)\nfor i in range(200): print('note', i)\n"
                "for i in range(3): print('a.cpp:3: error: oups')\nfor i in range(50): print('suite', i)\nraise SystemExit(7)")
        rc, s = self.xd("muet", sys.executable, "-c", code)
        self.assertEqual(rc, 7)
        self.assertEqual(s.count("\na.cpp:3: error: oups\n"), 1)      # répétée trois fois dans le journal
        self.assertIn("suite 49", s)
        self.assertLess(len(s), 1500)

    def test_reussite_breve_et_reglage(self):
        env = {k: v for k, v in os.environ.items() if k != "XD_QUIET"}
        self.assertEqual(self.xd("muet", "echo", "bonjour")[1].count("\n"), 1)
        r = subprocess.run([sys.executable, "-B", os.path.join(TOOLS, "xd"), "status"], capture_output=True, text=True, env=env)
        self.assertLess(r.stdout.index("== runtime"), r.stdout.index("== disque"))

    def test_formes_de_commande(self):
        ligne = "echo oups-$((1 + 1)); false | cat; " + ": rien; " * 60       # plus longue qu'un nom de fichier
        self.assertEqual(self.xd("muet", ligne)[0], 0)
        rc, s = self.xd("muet", "echo oups-$((1 + 1)); false | cat")
        self.assertEqual(rc, 1)          # échec du premier maillon du tube
        self.assertIn("\noups-2\n", s)
        rc, s = self.xd("muet", "XD_ESSAI=oui", "sh", "-c", "echo $XD_ESSAI; exit 4")
        self.assertEqual((rc, "\noui\n" in s), (4, True))

    def test_refus_sans_trace(self):
        for args, code, cause in ((("muet", "commande-absente"), 127, "introuvable"),
                                  (("planche", "/nonexistent/o.png", "/nonexistent/i.png"), 1, "image introuvable : /nonexistent/i.png")):
            r = subprocess.run([sys.executable, "-B", os.path.join(TOOLS, "xd"), *args], capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stderr.count("\n")), (code, 1), r.stderr)
            self.assertIn(cause, r.stderr)

    def test_lecteur_parti(self):
        r = subprocess.run(f"{sys.executable} -B {TOOLS}/xd lis {TOOLS}/xd:main | head -1", shell=True, capture_output=True, text=True)
        self.assertEqual((r.stdout.count("\n"), r.stderr), (1, ""))


if __name__ == "__main__":
    unittest.main()
