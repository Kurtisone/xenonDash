# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/appimage/AppRun : lecture des options et mise à jour système posée en zip à côté de l'AppImage (AppDir factice, import simulé)."""
import os
import shutil
import subprocess
import tempfile
import unittest
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# Import simulé : réussit si la mise à jour est complète (dash.xex et fin.bin)
IMPORT = """import os, sys
data, src = sys.argv[1:3]
print("IMPORT", src)
if not all(os.path.isfile(os.path.join(src, f)) for f in ("dash.xex", "fin.bin")):
    sys.exit("mise a jour incomplete")
os.makedirs(data, exist_ok=True)
for f in (".ready", "dash.xex"):
    open(os.path.join(data, f), "w").close()
"""


class AppRun(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="xd-apprun-")
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.app = os.path.join(self.tmp, "AppDir")
        share = os.path.join(self.app, "usr", "share", "xenondash")
        self.side = os.path.join(self.tmp, "a cote")
        bin_dir = os.path.join(self.tmp, "bin")
        for d in (os.path.join(share, "tools"), self.side, bin_dir):
            os.makedirs(d)
        shutil.copy(os.path.join(ROOT, "tools", "appimage", "AppRun"), self.app)
        for path, text in ((os.path.join(share, "version"), "2.0.13604.0\n"), (os.path.join(share, "gpu"), "xenos\n"),
                           (os.path.join(share, "tools", "xenondash_import.py"), IMPORT)):
            with open(path, "w") as f:
                f.write(text)
        for tool in ("notify-send", "zenity", "kdialog"):      # jamais de fenêtre ni de notification sur la machine de test
            with open(os.path.join(bin_dir, tool), "w") as f:
                f.write("#!/bin/sh\nexit 1\n")
            os.chmod(os.path.join(bin_dir, tool), 0o755)
        self.data = os.path.join(self.tmp, "data")
        self.env = {"PATH": bin_dir + ":" + os.environ["PATH"], "HOME": self.tmp, "XENONDASH_DATA": self.data,
                    "XENONDASH_GAMES_DIR": os.path.join(self.tmp, "Games"), "APPIMAGE": os.path.join(self.side, "XenonDash.AppImage"),
                    "XENONDASH_NO_LOG": "1"}

    def run_app(self, *args, **env):
        return subprocess.run(["sh", os.path.join(self.app, "AppRun"), *args], env={**self.env, **env}, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)

    def make_zip(self, name, files):
        with zipfile.ZipFile(os.path.join(self.side, name), "w") as z:
            for n in files:
                z.writestr(n, b"x")

    def test_missing_value(self):
        for args in (["--import"], ["--no-fullscreen", "--import"], ["--build-game"], ["--log_level=trace", "--modules"]):
            with self.subTest(args=args):
                r = self.run_app(*args)
                self.assertEqual(r.returncode, 2, r.stdout)
                self.assertIn(f"{args[-1]} : valeur manquante", r.stdout)

    def test_unknown_options_kept(self):
        r = self.run_app("--no-fullscreen", "--data-dir")
        self.assertEqual((r.returncode, r.stdout.strip()), (0, os.path.join(self.data, "2.0.13604.0")))

    def test_zip(self):
        self.make_zip("photos.zip", ["vacances/1.jpg"])
        self.make_zip("13604.zip", ["$systemupdate/dash.xex", "$systemupdate/fin.bin"])
        r = self.run_app("--games-dir")
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("IMPORT " + os.path.join(self.data, "cache", "13604", "$systemupdate"), r.stdout)
        self.assertEqual(os.listdir(os.path.join(self.data, "cache")), ["13604"])     # l'autre archive n'est pas dézippée

    def test_truncated_zip(self):
        self.make_zip("13604.zip", ["$systemupdate/dash.xex"] + [f"$systemupdate/{i}.bin" for i in range(50)] + ["$systemupdate/fin.bin"])
        path = os.path.join(self.side, "13604.zip")
        with open(path, "rb") as f:
            whole = f.read()
        with open(path, "r+b") as f:      # données abîmées au milieu, table des matières intacte
            f.seek(len(whole) // 4)
            f.write(b"\0" * 200)
        r = self.run_app("--games-dir")
        self.assertNotEqual(r.returncode, 0, r.stdout)
        self.assertIn("impossible", r.stdout)
        self.assertEqual(os.listdir(os.path.join(self.data, "cache")), [])
        with open(path, "wb") as f:       # archive téléchargée de nouveau
            f.write(whole)
        self.assertEqual(self.run_app("--games-dir").returncode, 0)

    def test_partial_cache_of_an_older_version(self):
        self.make_zip("13604.zip", ["$systemupdate/dash.xex", "$systemupdate/fin.bin"])
        old = os.path.join(self.data, "cache", "13604", "$systemupdate")
        os.makedirs(old)
        with open(os.path.join(old, "dash.xex"), "w"):
            pass
        self.assertNotEqual(self.run_app("--games-dir").returncode, 0)      # import refusé : le cache est jeté...
        self.assertEqual(self.run_app("--games-dir").returncode, 0)         # ... et refait au lancement suivant

    def test_failed_import_keeps_user_files(self):
        update = os.path.join(self.data, "cache", "à moi")
        os.makedirs(update)
        r = self.run_app("--import", update, "--games-dir", CACHE=self.tmp)
        self.assertNotEqual(r.returncode, 0)
        self.assertTrue(os.path.isdir(update))


if __name__ == "__main__":
    unittest.main()
