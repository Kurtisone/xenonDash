# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/jeu.py (`xd jeu`) et la planche de framecmp : lecture des journaux et des images vidées, sans jeu ni GPU."""
import ctypes
import io
import json
import os
import re
import subprocess
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import framecmp  # noqa: E402
import gdb_trace  # noqa: E402
import jeu  # noqa: E402
import radv  # noqa: E402


class Dossier(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.d = t.name

    def ecrit(self, nom, texte):
        p = os.path.join(self.d, nom)
        with open(p, "wb" if isinstance(texte, bytes) else "w") as f:
            f.write(texte)
        return p


class Journaux(Dossier):
    def test_fonction_absente_ou_pointeur_faux(self):
        j = self.ecrit("dash.log", "[t] [info] native_gpu: 31.5 FPS\n"
                       "[t] [error] [sys] Unregistered call to 0x82301230 (lr=0x82A00000), guest backtrace:\n"
                       "[t] [error] [sys] Unregistered call to 0xBF800000 (lr=0x82A49944), guest backtrace:\n"
                       "[t] [error] [sys] Unregistered call to 0x00000000 (lr=0x82A49944), guest backtrace:\n"
                       "[t] [warning] objet 0x3032B000 périmé\n[t] [warning] objet 0x30320000 périmé\n")
        fps, absents, absurdes, motifs = jeu.bilan_journal(j, code=(0x82000000, 0x83000000))
        self.assertEqual((fps, absents), (31.5, ["82301230"]))
        self.assertEqual(absurdes, {"BF800000": {"82A49944"}, "00000000": {"82A49944"}})
        self.assertEqual(motifs, [(2, "objet 0x3032B000 périmé")])

    def test_gpu_perdu_et_partie_coupee(self):
        self.assertEqual(jeu.sante(self.d), [])
        self.ecrit("out.log", "radv/amdgpu: The CS has been cancelled because the context is lost.\n" * 2)
        self.ecrit("garde.txt", "partie coupée : mémoire GPU à 7000 Mo\n")
        gpu, garde = jeu.sante(self.d)
        self.assertIn("2 x CS has been cancelled", gpu)
        self.assertIn("7000 Mo", garde)

    def test_garde_fou(self):
        pid = [os.getpid()]
        self.ecrit("radv-session.json", json.dumps({"rt": self.d, "pids": pid}))
        with mock.patch.object(jeu, "sess", return_value=mock.Mock(returncode=0)) as arret, \
                mock.patch.object(jeu, "memoire_gpu", side_effect=[(1, 100, 9), (1, 7000, 9)]):
            self.assertEqual(jeu.garde(self.d, 6000, pas=0), 0)
        arret.assert_called_once_with("stop", os.path.basename(self.d))
        self.ecrit("radv-session.json", json.dumps({"rt": os.path.join(self.d, "parti"), "pids": pid}))
        with mock.patch.object(jeu, "memoire_gpu", side_effect=AssertionError("session finie")):
            self.assertEqual(jeu.garde(self.d, 6000, pas=0), 0)


class Image(Dossier):
    DESSIN = ("[drawtex f7 {n}] tile 0 vs 00000000AAAA0001 ps 00000000BBBB0002 prim 4 count {c} x surface 00020500 color_info 00060000 blend 00010001 "
              "mask 0000000F depth_info 0 depthctl 00000076\n")

    def test_passes_reunies(self):
        j = self.ecrit("j.txt", self.DESSIN.format(n=1, c=30) + self.DESSIN.format(n=2, c=12) + "[resolvedump] /x/r00_1280x720.ppm moyenne 41\n"
                       + self.DESSIN.format(n=3, c=3) + self.DESSIN.format(n=4, c=5).replace("BBBB0002", "CCCC0003") + self.DESSIN.format(n=5, c=3))
        p = jeu.passes(j, 0)
        self.assertEqual([x[0] for x in p], ["dessins", "resolution", "dessins", "dessins"])
        self.assertEqual(p[0][2], [2, 42, 1, 2])
        self.assertEqual([x[2] for x in p[2:]], [[2, 6, 3, 5], [1, 5, 4, 4]])       # même état réuni malgré un autre dessin entre les deux
        self.assertEqual(p[0][1][:4], ("AAAA0001", "BBBB0002", 0x500, 4))
        self.assertEqual(jeu.passes(j, 8)[0][0], "resolution")      # dessins d'une autre image écartés

    def test_resume(self):
        texte = ["     2 dessins      42 sommets  vs …", "[1] r00 moyenne 41", "     1 dessins       3 sommets  vs …"]
        self.assertEqual(jeu.resume_passes(texte), ["[1] r00 moyenne 41  ← 2 dessins, 42 sommets", "après la dernière résolution : 1 dessins, 3 sommets"])
        long = [f"[{i}] r{i}" + ("  ⚠ NaN/inf 1" if i == 50 else "") for i in range(100)]
        court = jeu.resume_passes(long)
        self.assertEqual(len(court), 42)
        self.assertTrue(any("NaN" in l for l in court))             # une alerte n'est jamais coupée

    def test_valeurs_douteuses(self):
        def demi(*v):
            return b"".join(struct.pack("<e", x) for x in v)
        brut = demi(*[1.0] * 4, *[0.0, -2.0, 0.0, 1.0]) + demi(*[-0.0] * 4, *[0.5, float("nan"), 0, 0])     # 2 x 2 en RGBA
        self.assertEqual(jeu.valeurs_douteuses(brut, 2, 4), {"négatif": (1, 1, 0, 1, 0), "NaN/inf": (1, 1, 1, 1, 1)})

    def test_shader_sans_bruit(self):
        texte = "#define X\n\tfloat4 WVP[4] : packoffset(c12);\n\tfloat4 xr_c3 : packoffset(c3);\nvoid f() {}\nvoid main(\n\tout float4 oPos : POSITION,\n)\n{\n\tr0 = 0.0;\n\tr1.x = r2.y;\n}\n"
        propre = jeu.propre_au_shader(texte)
        self.assertIn("WVP[4]=c12", propre)
        self.assertIn("r1.x = r2.y;", propre)
        self.assertNotIn("xr_c3", propre)
        self.assertNotIn("void f", propre)

    def ppm(self, nom, w, h, rvb):
        return self.ecrit(nom, b"P6\n%d %d\n255\n" % (w, h) + bytes(rvb) * (w * h))

    def test_planche(self):
        a, b = self.ppm("a.ppm", 64, 32, (255, 0, 0)), self.ppm("b.ppm", 32, 64, (0, 255, 0))
        for case, taille in ((None, (32, 8)), ((40, 40), (80, 40))):
            png = os.path.join(self.d, "p.png")
            framecmp.montage([a, b], png, scale=4, cols=2, case=case)
            with open(png, "rb") as f:
                self.assertEqual(struct.unpack(">II", f.read(24)[16:]), taille)


class Manette(unittest.TestCase):
    def test_mots(self):
        self.assertEqual([radv.mot_manette(m) for m in ("A", "wait:2", "AXIS:LY:32767", "b:0.5", "raw:X y")], ["a", "wait:2", "axis:ly:32767", "b:0.5", "raw:X y"])
        for faux in ("wait", "wait:x", "axis:zz:1", "axis:ly", "bouton", "a:long"):
            with self.assertRaises(ValueError, msg=faux):
                radv.mot_manette(faux)

    def test_faute_vue_avant_de_jouer(self):
        cible = mock.Mock(tid="00000000")
        with mock.patch.object(jeu, "sess") as s, self.assertRaises(jeu.Refus):
            jeu.joue(cible, ["a", "strat"])
        s.assert_not_called()

    def test_panne_de_manette_dite(self):
        """La dernière ligne donne les mots en cours, la cause rendue par radv.py et l'état du jeu, pas une supposition."""
        rate = subprocess.CompletedProcess([], 1, None, "bavardage\nradv : personne ne lit la manette\n")
        vif, mort = {"pids": [os.getpid()]}, {"pids": [2 ** 30]}
        for etats, etat in (([vif, vif], "en marche"), ([vif, mort], "arrêté")):      # avant la suite, puis après l'échec
            with mock.patch.object(jeu, "sess", return_value=rate), mock.patch.object(jeu.cibles, "lit_json", side_effect=etats):
                with self.assertRaisesRegex(jeu.Refus, rf"\(a wait:2\) : radv : personne ne lit la manette ; jeu {etat}"):
                    jeu.joue(mock.Mock(tid="00000000"), ["a", "wait:2", "shot:x"])

    def test_jeu_deja_arrete(self):
        """Refus immédiat, avec la raison du garde-fou, sans toucher à la manette."""
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "garde.txt"), "w", encoding="utf-8") as f:
                f.write("partie coupée : mémoire GPU à 7000 Mo\n")
            with mock.patch.object(jeu, "sess") as s, mock.patch.object(jeu, "dossier_session", return_value=d), \
                 mock.patch.object(jeu.cibles, "lit_json", return_value={"pids": [2 ** 30]}):
                with self.assertRaisesRegex(jeu.Refus, "jeu arrêté.*7000 Mo"):
                    jeu.joue(mock.Mock(tid="00000000"), ["a"])
            s.assert_not_called()

    def test_parcours(self):
        import tomllib
        with open(os.path.join(jeu.RACINE, "tools", "parcours.toml"), "rb") as f:
            for tid, p in tomllib.load(f).items():
                self.assertRegex(tid, "^[0-9A-F]{8}$")
                for nom in p["vers"]:       # chaque mot est jouable : le RE se compile, la manette connaît le reste
                    for m in jeu.developpe(tid, ["a", f"vers:{nom}"]):
                        re.compile(m) if m.startswith("jusqua:") else jeu.mot_kinect(m) or jeu.mot_ecran(m) or radv.mot_manette(m)
        with self.assertRaises(jeu.Refus):
            jeu.developpe("4D5307DC", ["vers:nulle-part"])

    def test_mot_ecran(self):
        self.assertIsNone(jeu.mot_ecran("a"))
        points = jeu.mot_ecran("ecran:0,0=102030+1279,719=FFffFF")
        self.assertEqual(points, [(0, 0, (16, 32, 48)), (1279, 719, (255, 255, 255))])
        self.assertEqual(jeu.mot_ecran("ecran:5,6"), [(5, 6, None)])
        for faux in ("ecran:", "ecran:1280,0=000000", "ecran:1,2=12345", "ecran:1,2=000000+"):
            with self.assertRaises(ValueError):
                jeu.mot_ecran(faux)
        image = (2, 2, bytes([16, 32, 48]) + bytes(6) + bytes([250, 240, 255]))      # image plus petite : coordonnées ramenées à sa taille
        lus = jeu.points_lus(image, points)
        self.assertEqual(lus, [(16, 32, 48), (250, 240, 255)])
        self.assertTrue(jeu.ecran_vu(lus, points))
        self.assertFalse(jeu.ecran_vu([(16, 32, 48), (250, 220, 255)], points))
        self.assertTrue(jeu.ecran_vu([(1, 2, 3)], [(5, 6, None)]))

    def test_parcours_imbriques(self):
        with mock.patch.object(jeu, "parcours", return_value=([], {"un": ["a"], "deux": ["vers:un", "b"], "soi": ["vers:soi"]})):
            self.assertEqual(jeu.developpe("x", ["vers:deux", "vers:un"]), ["a", "b", "a"])
            with self.assertRaises(jeu.Refus):
                jeu.developpe("x", ["vers:soi"])

    def test_joueur_kinect(self):
        self.assertIsNone(jeu.mot_kinect("wait:2"))
        self.assertEqual(jeu.mot_kinect("main:640,360,4"), ("main", [640, 360, 4]))
        self.assertEqual(jeu.mot_kinect("pose:reel"), ("pose", []))
        for faux in ("main:1", "pose:1,2", "bouge:", "pose:haut"):
            with self.assertRaises(ValueError, msg=faux):
                jeu.mot_kinect(faux)
        # Curseur décalé par la posture du joueur : corrigé en lisant la mémoire ; sans adresse connue, premier jet seul.
        poses = []
        lu = jeu.vise(790, 530, lambda: (3 * poses[-1][0] - .2, 3.2 * poses[-1][1] + .3), lambda x, y: poses.append((x, y)))
        self.assertTrue(abs(lu[0] - .234) < .06 and abs(lu[1] + .472) < .07 and 1 < len(poses) < 6, (lu, poses))
        poses.clear()
        self.assertIsNone(jeu.vise(1280, 0, lambda: None, lambda x, y: poses.append((x, y))))
        self.assertTrue(len(poses) == 1 and poses[0][0] > .25 and poses[0][1] > .25)      # à droite et au-dessus de l'épaule
        with tempfile.TemporaryDirectory() as d, mock.patch.object(jeu.time, "sleep"), mock.patch.object(jeu, "reglages", return_value={}):
            with self.assertRaises(jeu.Refus):      # partie lancée sans joueur Kinect
                jeu.joue_kinect(mock.Mock(tid="x"), d, "pose", [1, 2, 3])
            jeu.ecrit_pose(d, ())
            jeu.joue_kinect(mock.Mock(tid="x"), d, "main", [640, 360])
            with open(os.path.join(d, "pose.txt"), encoding="ascii") as f:
                self.assertEqual(f.read(), "0.050 -0.550 -0.050")      # bras baissés à la fin


    def test_capteur_fige(self):
        """REC:N : les images 0..N-1 telles quelles, puis N sans le buste, en boucle sur elle seule."""
        with tempfile.TemporaryDirectory() as t:
            rec = os.path.join(t, "rec")
            os.makedirs(rec)
            for i in range(4):
                for sorte in ("depth", "color"):
                    with open(os.path.join(rec, f"{sorte}_{i:04d}.bin"), "wb") as f:
                        f.write(bytes([i]) * (640 * 480 * 2))
            with open(os.path.join(rec, "meta.txt"), "w") as f:
                f.write("bcd=010B")
            for _ in range(2):      # deuxième lancement : refait, l'enregistrement reste intact
                d = jeu.fige_capteur(rec, os.path.join(t, "s-capteur"), 2)
            self.assertEqual(sorted(os.listdir(d)), [f"{s}_{i:04d}.bin" for s in ("color", "depth") for i in range(3)] + ["meta.txt"])
            self.assertEqual(len(os.listdir(rec)), 9)
            with open(os.path.join(d, "depth_0002.bin"), "rb") as f:
                p = f.read()
            self.assertEqual((len(p), p[:2], p[260 * 1280 - 2:260 * 1280 + 2]), (640 * 480 * 2, b"\x07\xff", b"\x07\xff\x02\x02"))
            with open(os.path.join(d, "meta.txt")) as f:
                self.assertEqual(f.read(), "bcd=010B\nboucle=2\n")
            with self.assertRaises(jeu.Refus):
                jeu.fige_capteur(rec, d, 9)


class Trace(unittest.TestCase):
    def test_ecrivain(self):
        """`ecrit:` : la pile hôte réduite aux fonctions invitées ; l'hôte n'apparaît que s'il écrit lui-même."""
        chemin = gdb_trace.chemin
        self.assertEqual(chemin(["__imp__sub_1", "sub_1", "sub_2", "runtime::Appel(int)", "sub_3"]), "sub_1 ← sub_2 ← sub_3")
        self.assertEqual(chemin(["memcpy(void*)", "xam::Copie", "sub_9"]), "memcpy ← sub_9")
        self.assertEqual(chemin(["", ""]), "?")

    def test_zones(self):
        self.assertEqual(jeu.zones(["r3", "r4:8", "r31+0x10:2", "r5-4"]), [["r3", 0, 4], ["r4", 0, 8], ["r31", 16, 2], ["r5", -4, 4]])
        for faux in ("r32", "r3:65", "r3:0", "f1:4", "[r3]:4"):
            with self.assertRaises(jeu.Refus, msg=faux):
                jeu.zones([faux])

    def test_conditions(self):
        self.assertEqual(jeu.conditions(["r4=3", "[r3]=0", "[r3 + 0x10] != 0x82000000", "lr=0x82A49944"]),
                         [[False, "r4", 0, True, 3], [True, "r3", 0, True, 0], [True, "r3", 16, False, 0x82000000],
                          [False, "lr", 0, True, 0x82A49944]])
        for faux in ("r4", "[r3=0", "r3]=0", "r3==0", "r3>4"):
            with self.assertRaises(jeu.Refus, msg=faux):
                jeu.conditions([faux])

    def test_registres_du_contexte(self):
        """Décalages lus par gdb_trace.py = ordre des champs de PPCContext (sinon les arguments affichés seraient faux, sans erreur)."""
        with open(os.path.join(jeu.RACINE, "runtime", "include", "runtime", "ppc", "context.h"), encoding="utf-8") as f:
            corps = f.read().split("struct alignas(0x40) PPCContext {", 1)[1]
        champs = re.findall(r"^\s+(?:PPCRegister|uint64_t) (\w+);", corps, re.M)
        champs = champs[:champs.index("ctr") + 1]
        self.assertEqual({n: 8 * i for i, n in enumerate(champs)}, gdb_trace.REGS)
        self.assertEqual(gdb_trace.mots(bytes(range(8))), "00010203 04050607")


class Memoire(Dossier):
    def test_adresses(self):
        self.assertEqual([jeu.adresse_hote(z) for z in ("82D33C58", "0x82D33C58:32", "p:1B8B2000:0x100")],
                         [(0x82D33C58, 64), (0x82D33C58, 32), (0x11B8B2000, 256)])
        for faux in ("p:20000000", "xyz", "82D33C58:", "123456789"):
            with self.assertRaises(jeu.Refus, msg=faux):
                jeu.adresse_hote(faux)

    def test_lignes_identiques_comptees(self):
        lignes = jeu.vide_mots(0x1000, bytes(64) + b"Xbox 360" + bytes(8))
        self.assertEqual(lignes, ["00001000 00000000 00000000 00000000 00000000  " + "." * 16, "         … 3 lignes identiques",
                                  "00001040 58626F78 20333630 00000000 00000000  Xbox 360........"])

    def test_lecture_et_changement(self):
        """Lit la mémoire d'un vrai processus (celui du test), à la base annoncée par le journal."""
        zone = ctypes.create_string_buffer(b"\x00\x40\x80\xff" * 16, 64)
        self.ecrit("dash.log", f"virtual base 0x{ctypes.addressof(zone) - 0x1000:X}\n")
        self.ecrit("radv-session.json", json.dumps({"pids": [os.getpid()]}))
        with mock.patch.object(jeu, "dossier_session", return_value=self.d), mock.patch("sys.stdout", new_callable=io.StringIO) as ecran:
            self.assertEqual(jeu.memoire(mock.Mock(tid="00000000"), ["1000:64", "--image", "4x4"]), 0)
            with mock.patch.object(jeu.time, "sleep", side_effect=lambda s: ctypes.memset(zone, 1, 3)):
                jeu.memoire(mock.Mock(tid="00000000"), ["1000:64", "--apres", "1"])
        self.assertIn("min 0 max 255", ecran.getvalue())
        self.assertIn("3 octets changés en 1 s", ecran.getvalue())
        with open(os.path.join(self.d, "mem_100064.png"), "rb") as f:
            self.assertEqual(struct.unpack(">II", f.read(24)[16:]), (4, 4))

    def test_sans_partie(self):
        with mock.patch.object(jeu, "dossier_session", return_value=self.d), self.assertRaises(jeu.Refus):
            jeu.memoire(mock.Mock(tid="00000000"), ["1000"])


if __name__ == "__main__":
    unittest.main()
