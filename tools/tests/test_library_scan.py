# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests de tools/game_library.py : init, scan (dossiers, liens symboliques, ISO, GOD, non-jeux, erreurs), cache, toml.

Lancer : python3 -m unittest discover -s tools/tests -p 'test_library_*.py'   (depuis la racine du dépôt)
Écrit uniquement dans un dossier temporaire (XD_TEST_TMP ou tempfile) ; XDG_DATA_HOME et XENONDASH_GAMES_DIR y pointent.
"""
import json
import os
import struct
import subprocess
import sys
import time
import tomllib
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
import game_library as gl  # noqa: E402
import test_library_formats as tf  # noqa: E402
import xcontainer as xc  # noqa: E402


def patched_xex(title_id):
    """Copie en mémoire du XEX de Skate dont le TitleID de l'en-tête d'exécution est changé."""
    x = bytearray(tf.rfile(tf.SKATE_XEX))
    n = struct.unpack_from(">I", x, 0x14)[0]
    for i in range(n):
        k, v = struct.unpack_from(">II", x, 0x18 + 8 * i)
        if k == 0x40006:
            struct.pack_into(">I", x, v + 12, title_id)
    return bytes(x)


class GameType(unittest.TestCase):
    """XBLA = paquet 0xD0000, ou XEX « téléchargeable » (jeu XBLA extrait) ; un disque n'en est pas un."""

    def test_game_type(self):
        for ctype, title_type, attendu in (
                (0xD0000, None, "arcade"), (0xD0000, 3, "arcade"), (None, 3, "arcade"),
                (None, 1, "game"), (None, None, "game"), (0x7000, 1, "game"), (0x4000, None, "game"),
                (0x80000, 3, "demo"), (None, 2, "demo"), (0xE0000, 3, "xna")):
            self.assertEqual(gl.game_type(ctype, title_type), attendu, (ctype, title_type))


@unittest.skipUnless(os.path.isfile(tf.SKATE_XEX) and os.path.isdir(tf.TRIALS_PKG_DIR) and tf.DECODEUR, "jeux réels ou décodeur XEX absents")
class Scan(tf.TmpCase):
    def setUp(self):
        super().setUp()
        self.games = os.path.join(self.tmp, "Games")
        self.data = os.path.join(self.tmp, "data")
        self.out = os.path.join(self.data, "xenondash", "library")
        os.environ["XDG_DATA_HOME"] = self.data
        os.environ["XENONDASH_GAMES_DIR"] = self.games
        self.addCleanup(os.environ.pop, "XDG_DATA_HOME", None)
        self.addCleanup(os.environ.pop, "XENONDASH_GAMES_DIR", None)
        gl.init()
        # liens symboliques vers les jeux réels (lecture seule)
        os.symlink(tf.SKATE_DIR, os.path.join(self.games, "Skate"))
        os.symlink(os.path.dirname(os.path.dirname(tf.TRIALS_PKG_DIR)), os.path.join(self.games, "hdd"))
        sub = os.path.join(self.games, "disques")
        os.makedirs(sub)
        # ISO synthétique d'un second titre (45410899), à un décalage XGD3
        with open(os.path.join(sub, "autre.iso"), "wb") as o:
            tf.write_xdvdfs(o, {"default.xex": patched_xex(0x45410899), "data/x.bin": b"x"}, base=0x02080000)
        # GOD synthétique du même XEX que Skate : doublon de TitleID
        img = os.path.join(self.tmp, "img.bin")
        with open(img, "wb") as o:
            tf.write_xdvdfs(o, {"default.xex": tf.rfile(tf.SKATE_XEX)})
        tf.write_god(os.path.join(sub, "0123456789ABCDEF"), img, title="Skate GOD")
        os.remove(img)
        # non-jeux et fichiers douteux
        if os.path.isfile(tf.FIRMWARE_PIRS):
            os.symlink(tf.FIRMWARE_PIRS, os.path.join(sub, "mise_a_jour_systeme"))
        tf.wfile(os.path.join(sub, "notes.txt"), b"rien")
        tf.wfile(os.path.join(sub, "corrompu"), b"LIVE" + b"\0" * 0x9800)
        os.symlink(self.games, os.path.join(sub, "boucle"))       # boucle de liens : ne doit pas bloquer

    def test_scan(self):
        lib = gl.scan()
        self.assertEqual(sorted(lib["games"]), ["45410813", "45410899", "58411401"])
        sk = lib["games"]["45410813"]
        self.assertEqual((sk["name"], sk["format"], sk["version"], sk["type"]), ("skate.", "dir", "0.0.0.3", "game"))
        self.assertEqual([a["format"] for a in sk["alternates"]], ["god"])
        tr = lib["games"]["58411401"]
        self.assertEqual((tr["name"], tr["format"], tr["type"]), ("Trials Fusion", "stfs", "arcade"))
        self.assertEqual(lib["games"]["45410899"]["format"], "xdvdfs")
        for g in lib["games"].values():
            self.assertTrue(os.path.isabs(g["source"]) and os.path.isabs(g["icon"]))
            self.assertEqual(tf.rfile(g["icon"])[:4], b"\x89PNG")
        reasons = [n["reason"] for n in lib["not_games"]]
        if os.path.isfile(tf.FIRMWARE_PIRS):
            self.assertTrue(any("mise à jour" in r for r in reasons), reasons)
        self.assertTrue(any(e["source"].endswith("corrompu") for e in lib["errors"]) or
                        any(n["source"].endswith("corrompu") for n in lib["not_games"]))
        self.assertTrue(any(u.endswith("notes.txt") for u in lib["unrecognized"]))
        # fichiers produits
        with open(os.path.join(self.out, "games.auto.toml"), "rb") as f:
            t = tomllib.load(f)
        self.assertIs(t["library"], True)
        self.assertEqual(t["game"]["58411401"]["name"], "Trials Fusion")
        self.assertEqual(t["game"]["45410813"]["recipe"], os.path.join(self.games, "Skate"))
        self.assertEqual(t["game"]["45410813"]["icon"], os.path.join(self.out, "icons", "45410813.png"))
        with open(os.path.join(self.out, "library.json")) as f:
            j = json.load(f)
        self.assertEqual(j["schema"], gl.SCHEMA)
        self.assertIn("sources", j)

    def test_cache_incremental(self):
        gl.scan()
        t = time.time()
        lib = gl.scan()
        dt = time.time() - t
        self.assertEqual(lib["sources_reused"], lib["sources_total"])
        self.assertLess(dt, 1.0)
        # un fichier modifié est relu, le reste reste en cache
        p = os.path.join(self.games, "disques", "notes.txt")
        tf.wfile(p, b"change")
        os.utime(p, (time.time() + 5, time.time() + 5))
        lib = gl.scan()
        self.assertEqual(lib["sources_reused"], lib["sources_total"] - 1)
        # un jeu retiré disparaît, icône comprise
        os.remove(os.path.join(self.games, "disques", "autre.iso"))
        lib = gl.scan()
        self.assertNotIn("45410899", lib["games"])
        self.assertFalse(os.path.exists(os.path.join(self.out, "icons", "45410899.png")))

    def test_cli(self):
        env = dict(os.environ)
        r = subprocess.run([sys.executable, "-I", os.path.join(os.path.dirname(HERE), "game_library.py"), "scan", "--json"],
                           capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("45410813", json.loads(r.stdout)["games"])
        r = subprocess.run([sys.executable, "-I", os.path.join(os.path.dirname(HERE), "game_library.py"), "list"],
                           capture_output=True, text=True, env=env)
        self.assertIn("Trials Fusion", r.stdout)


class Relecture(tf.TmpCase):
    """Un fichier illisible n'arrête pas l'inventaire, et ce qui est corrigé ensuite est relu."""

    def setUp(self):
        super().setUp()
        self.games, self.out = os.path.join(self.tmp, "Games"), os.path.join(self.tmp, "out")
        os.makedirs(self.games)

    def test_nom_dans_un_autre_encodage(self):
        tf.wfile(os.path.join(os.fsencode(self.games), b"lisez\xe9.nfo"), b"x")
        d = os.path.join(self.games, "Jeu")
        os.makedirs(d)
        tf.wfile(os.path.join(d, "default.xex"), tf.xex_factice())
        lib = gl.scan(self.games, self.out)
        self.assertEqual(list(lib["games"]), ["41420001"])
        self.assertEqual([e["source"] for e in lib["errors"]], [os.path.join(self.games, "lisez\ufffd.nfo")])

    def test_data_copie_apres_l_en_tete(self):
        img, hdr = os.path.join(self.tmp, "img.bin"), os.path.join(self.games, "0123456789ABCDEF")
        with open(img, "wb") as o:
            tf.write_xdvdfs(o, {"default.xex": tf.xex_factice()})
        data = tf.write_god(hdr, img)
        os.rename(data, data + ".ailleurs")
        os.rename(data + ".ailleurs", os.path.join(self.tmp, "data"))
        self.assertEqual(len(gl.scan(self.games, self.out)["errors"]), 1)
        os.rename(os.path.join(self.tmp, "data"), data)
        lib = gl.scan(self.games, self.out)
        self.assertEqual((lib["errors"], list(lib["games"])), ([], ["41420001"]))

    def test_default_xex_en_capitales_encore_en_copie(self):
        d = os.path.join(self.games, "Jeu")
        os.makedirs(d)
        x = os.path.join(d, "Default.xex")
        tf.wfile(x, tf.xex_factice()[:0x40] + bytes(0x40))
        self.assertEqual(gl.scan(self.games, self.out)["games"], {})
        tf.wfile(x, tf.xex_factice())
        self.assertEqual(list(gl.scan(self.games, self.out)["games"]), ["41420001"])


class Dlc(tf.TmpCase):
    NOM = "0123456789ABCDEF0123456789ABCDEF0123456741"

    def setUp(self):
        super().setUp()
        self.games, self.out = os.path.join(self.tmp, "Games"), os.path.join(self.tmp, "out")
        self.content = os.path.join(self.tmp, "data", "Content")
        self.src = os.path.join(self.games, "Pack", "41420001", "00000002", self.NOM)
        os.makedirs(os.path.dirname(self.src))
        b = tf.StfsBuilder(content_type=0x2, title_id=0x41420001, title="Synth DLC")
        b.add("pack.pak", b"x" * 100)
        b.build(self.src)
        self.dest = os.path.join(self.content, "0000000000000000", "41420001", "00000002", self.NOM)

    def scan(self):
        lib = gl.scan(self.games, self.out, content=self.content)
        self.assertEqual((lib["games"], lib["not_games"], lib["errors"]), ({}, [], []))
        return [(d["name"], d["status"]) for d in lib["dlc"]]

    def test_copie_une_fois(self):
        self.assertEqual(self.scan(), [("Synth DLC", "copié")])
        self.assertEqual(tf.rfile(self.dest), tf.rfile(self.src))
        self.assertEqual(self.scan(), [("Synth DLC", "installé")])

    def test_supprime_depuis_le_dashboard(self):
        self.scan()
        os.remove(self.dest)
        self.assertEqual(self.scan(), [("Synth DLC", "supprimé")])
        self.assertFalse(os.path.exists(self.dest))
        # retiré du dossier de jeux puis remis : réinstallé
        ailleurs = os.path.join(self.tmp, "ailleurs")
        os.rename(self.src, ailleurs)
        self.assertEqual(self.scan(), [])
        os.rename(ailleurs, self.src)
        self.assertEqual(self.scan(), [("Synth DLC", "copié")])

    def test_dossier_de_jeux_absent(self):
        self.scan()
        os.remove(self.dest)
        os.rename(self.games, self.games + ".ailleurs")
        gl.scan(self.games, self.out, content=self.content)
        os.rename(self.games + ".ailleurs", self.games)
        self.assertEqual(self.scan(), [("Synth DLC", "supprimé")])

    def test_sans_disque_dur_et_nom_trop_long(self):
        os.rename(self.src, self.src + " (copie)")
        lib = gl.scan(self.games, self.out)
        self.assertEqual([d["status"] for d in lib["dlc"]], ["trouvé"])
        self.assertFalse(os.path.exists(self.content))
        [d] = gl.scan(self.games, self.out, content=self.content)["dlc"]
        self.assertTrue(gl.DLC_NAME.fullmatch(os.path.basename(d["path"])))
        self.assertTrue(os.path.basename(d["path"]).endswith("41"))


class Init(tf.TmpCase):
    def test_init(self):
        d = os.path.join(self.tmp, "a", "Games")
        r = gl.init(d)
        self.assertTrue(r["readme_created"])
        self.assertTrue(os.path.isfile(os.path.join(d, "LISEZMOI.txt")))
        self.assertFalse(gl.init(d)["readme_created"])
        self.assertEqual(gl.scan(d, os.path.join(self.tmp, "out"))["games"], {})


if __name__ == "__main__":
    unittest.main()
