# SPDX-License-Identifier: GPL-3.0-or-later
"""Outils du chantier sans Dashboard : copies creuses, manette virtuelle, worktrees de `xd sync`, chemins de xd_ghidra."""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock
from importlib.machinery import SourceFileLoader

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import banc  # noqa: E402
import nettoyage  # noqa: E402
import radv  # noqa: E402


def charge(nom, chemin):
    spec = importlib.util.spec_from_loader(nom, SourceFileLoader(nom, chemin))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


sys.dont_write_bytecode, garde = True, sys.dont_write_bytecode     # pas de « tools/xdc » à côté du script
xd = charge("xd", os.path.join(TOOLS, "xd"))
sys.dont_write_bytecode = garde


class Temp(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix="xd-outils-")
        self.addCleanup(t.cleanup)
        self.t = t.name


class Traducteur(Temp):
    """`xd test` refait le traducteur de shaders déjà construit avant de l'essayer."""
    def setUp(self):
        super().setUp()
        os.makedirs(os.path.join(self.t, "tools"))
        self.temoin = os.path.join(self.t, "construit")
        self.script("touch " + self.temoin)
        for p in (mock.patch.object(xd, "RACINE", self.t), mock.patch.dict(os.environ, {"XD_QUIET": "1"})):
            p.start()
            self.addCleanup(p.stop)

    def script(self, texte):
        with open(os.path.join(self.t, "tools", "build_xenosrecomp.sh"), "w") as f:
            f.write(texte + "\n")

    def deja_construit(self):
        os.makedirs(os.path.join(self.t, "ngpu_core", "translator", "build"))
        open(os.path.join(self.t, "ngpu_core", "translator", "build", "build.ninja"), "w").close()

    def test_jamais_construit(self):
        xd.traducteur_a_jour()
        self.assertFalse(os.path.exists(self.temoin))

    def test_refait(self):
        self.deja_construit()
        xd.traducteur_a_jour()
        self.assertTrue(os.path.exists(self.temoin))

    def test_echec_arrete(self):
        self.deja_construit()
        self.script("echo 'error: a.cpp'; exit 3")
        with mock.patch("sys.stdout"), self.assertRaises(SystemExit) as e:
            xd.traducteur_a_jour()
        self.assertEqual(e.exception.code, 3)


class CopieCreuse(Temp):
    def test_trous_gardes(self):
        """Une partition virtuelle de jeu fait 16 Go dont quelques Mo écrits : la copie ne doit pas la remplir de zéros."""
        src, dst = os.path.join(self.t, "a"), os.path.join(self.t, "b")
        with open(src, "wb") as f:
            f.write(b"debut")
            f.seek(64 << 20)
            f.write(b"milieu")
            f.truncate(96 << 20)
        os.utime(src, (1000, 1000))
        banc.copie_creuse(src, dst)
        self.assertEqual((os.path.getsize(dst), os.stat(dst).st_mtime), (96 << 20, 1000))
        self.assertLess(os.stat(dst).st_blocks * 512, 8 << 20)
        with open(src, "rb") as a, open(dst, "rb") as b:
            self.assertEqual(a.read(), b.read())

    def test_segments(self):
        """Contenu identique avec des segments plus grands que les tampons, dont deux dans la même fenêtre de lecture (xam.xex)."""
        src, dst = os.path.join(self.t, "a"), os.path.join(self.t, "b")
        with open(src, "wb") as f:
            for debut, taille in ((0, 4096), (8192, 300_000), (2 << 20, 3 << 20), (9 << 20, 5), (12 << 20, 1_500_001)):
                f.seek(debut)
                f.write(os.urandom(taille))
            f.truncate(20 << 20)
        self.assertLess(os.stat(src).st_blocks * 512, 20 << 20, "système de fichiers sans trous : cas non couvert")
        banc.copie_creuse(src, dst)
        with open(src, "rb") as a, open(dst, "rb") as b:
            self.assertTrue(a.read() == b.read(), "copie différente de l'original")

    def test_fichier_vide_et_lien(self):
        src, dst, lien = (os.path.join(self.t, n) for n in ("a", "b", "l"))
        open(src, "w").close()
        banc.copie_creuse(src, dst)
        self.assertEqual(os.path.getsize(dst), 0)
        os.symlink("a", lien)
        banc.copie_creuse(lien, os.path.join(self.t, "l2"), follow_symlinks=False)
        self.assertEqual(os.readlink(os.path.join(self.t, "l2")), "a")


class Manette(Temp):
    def setUp(self):
        super().setUp()
        self.fifo = os.path.join(self.t, "pad")
        os.mkfifo(self.fifo)
        self.addCleanup(lambda: [os.close(radv._tubes.pop(f)) for f in list(radv._tubes)])

    def test_personne_au_bout(self):
        """Dashboard mort : une erreur, pas une attente sans fin."""
        with self.assertRaises(SystemExit):
            radv._ecrit(self.fifo, ["A"], délai=0.3)

    def lit(self, n, attente=0.0):
        """Lecteur du jeu : ouvre, lit jusqu'à la fin de fichier, rouvre ; `n` lignes en tout."""
        lu = []

        def lecteur():
            time.sleep(attente)
            while len(lu) < n:
                with open(self.fifo) as f:
                    for l in f:
                        lu.append(l.strip())
                        if len(lu) == n:
                            return
        t = threading.Thread(target=lecteur, daemon=True)
        t.start()
        return lu, t

    def test_lecteur_en_retard(self):
        lu, t = self.lit(2, 0.4)
        radv._ecrit(self.fifo, ["A", "B"], délai=10)
        t.join(10)
        self.assertEqual(lu, ["A", "B"])

    def test_ecritures_collees(self):
        """Le lecteur fermait son tube entre deux écritures : EPIPE une fois sur deux, ligne perdue ou non."""
        voulu = [str(i) for i in range(300)]
        lu, t = self.lit(len(voulu))
        for l in voulu:
            radv._ecrit(self.fifo, [l], délai=5)
        t.join(10)
        self.assertEqual(lu, voulu)

    def test_tube_recree(self):
        """Le jeu qui succède au Dashboard recrée le tube : la suite des commandes va à lui, pas à l'ancien lecteur."""
        avant, t = self.lit(1)
        radv._ecrit(self.fifo, ["A"], délai=5)
        t.join(5)
        os.unlink(self.fifo)
        os.mkfifo(self.fifo)
        apres, t = self.lit(1)
        radv._ecrit(self.fifo, ["B"], délai=5)
        t.join(5)
        self.assertEqual((avant, apres), (["A"], ["B"]))


class EtatXam(Temp):
    def test_cle_copiee_reste_isole(self):
        vrai, essai = os.path.join(self.t, "vrai"), os.path.join(self.t, "essai")
        os.makedirs(vrai)
        with mock.patch.dict(os.environ, DASH_XAM_STATE=vrai):
            self.assertEqual(banc.etat_xam(essai), {})          # rien à copier : le Dashboard crée sa clé
            open(os.path.join(vrai, "local_console.key"), "wb").write(b"k" * 32)
            open(os.path.join(vrai, "session.txt"), "w").write("xuid0=1\n")
            env = banc.etat_xam(essai)
        self.assertEqual(env, {"DASH_XAM_STATE": os.path.join(essai, "xam")})
        self.assertEqual(os.listdir(env["DASH_XAM_STATE"]), ["local_console.key"])   # la session de l'utilisateur n'est pas reprise


class Sync(Temp):
    def git(self, *a, cwd=None):
        subprocess.run(["git", "-c", "user.name=x", "-c", "user.email=x@x", *a], cwd=cwd or self.t, check=True, capture_output=True)

    def test_worktree_avec_du_travail(self):
        self.git("init", "-q", "-b", "main")
        self.git("commit", "-q", "--allow-empty", "-m", "a")
        w = os.path.join(self.t, "w")
        self.git("worktree", "add", "-q", "-b", "essai", w)
        self.assertFalse(nettoyage.travail_en_cours(w))
        open(os.path.join(w, "nouveau.txt"), "w").close()
        self.assertTrue(nettoyage.travail_en_cours(w))
        self.assertFalse(nettoyage.travail_en_cours(os.path.join(self.t, "disparu")))


class Processus(unittest.TestCase):
    def test_shell_dash_du_systeme(self):
        """`/bin/sh` est « dash » sur Debian et Ubuntu : `xd clean` ne doit pas l'arrêter."""
        exe = {"/proc/11/exe": "/usr/bin/dash", "/proc/12/exe": "/depot/out/build/dash", "/proc/13/exe": "/bin/weston"}
        with mock.patch.object(xd.subprocess, "run", lambda *a, **k: mock.Mock(stdout="11\n12\n13\n")), \
                mock.patch.object(xd.os.path, "realpath", exe.get):
            self.assertEqual((xd.pids("dash"), xd.pids("xdgame")), ([12], [11, 12, 13]))

    def test_option_inconnue_de_appimage(self):
        with mock.patch.object(xd, "c_build", side_effect=AssertionError("construction lancée")), self.assertRaises(SystemExit):
            xd.c_appimage(mock.Mock(extra=["--no-stripp"], no_build=False, dry_run=False))

    def test_rappel_du_banc(self):
        self.assertEqual(xd.rappel_banc(["docs/ngpu_core.md", "tools/xd"]), "")
        self.assertIn("ngpu_core/ modifié", xd.rappel_banc(["README.md", "ngpu_core/src/renderer.cpp"]))


def xd_device():
    return charge("xd_device", os.path.join(TOOLS, "ghidra", "xd_device.py"))


class Peripherique(unittest.TestCase):
    """xd_ghidra sur un jeu : structure D3DDevice, prototypes et fonctions EDRAM."""

    LAYOUT = {"register_groups": [10368, 10444, 10528, 10548, 10596, 10680, 10832], "fetch_constants": 1152,
              "vertex_constants": 1920, "index_buffer": 12812}

    def test_champs_nommes_sans_recouvrement(self):
        d = xd_device()
        fields = d.device_fields(self.LAYOUT, {"tile_predicate": 13084, "reg_copy_dest_base": 10780}, depth_surface=0x3220)
        at = {name: off for off, name, *_ in fields}
        self.assertEqual((at["RB_SURFACE_INFO"], at["RB_DEPTH_INFO"], at["tile_predicate"]), (10368, 10376, 13084))
        self.assertEqual((at["render_target_surface"], at["depth_stencil_surface"]), (0x3210, 0x3220))
        self.assertEqual(at["PA_CL_POINT_CULL_RAD"], 10860)
        self.assertNotIn("PA_CL_UCP_0_X", at)               # après 10864, champs du CPU
        self.assertEqual(at["RB_COPY_DEST_BASE"], 10780)    # la table de registres retrouve le décalage mesuré par d3d_match
        ends = [off + d.SIZES[t] * n for off, _, t, n, _ in fields]
        self.assertTrue(all(end <= f[0] for end, f in zip(ends, fields[1:])))

    def test_prototype_sans_sommet_de_base(self):
        d = xd_device()
        self.assertEqual([p[2] for p in d.prototype("DrawIndexedVertices", False)[1]], ["r3", "r4", "r5", "r6"])
        self.assertEqual(len(d.prototype("DrawIndexedVertices")[1]), 5)

    def ecrits(self, words):
        """{(décalage, indexé)} des écritures au périphérique d'une fonction."""
        return {(off, indexed) for store, off, _, indexed, origin, _ in xd_device().analyse(words, 0x82000000)[0]
                if store and not isinstance(origin, tuple)}

    def test_copies_et_appels(self):
        d = xd_device()
        words = [0x7C7F1B78,     # mr r31, r3
                 0x90832888,     # stw r4, 0x2888(r3)
                 0x397F2880,     # addi r11, r31, 0x2880
                 0x48000005,     # bl : r3 et r11 perdus, r31 gardé
                 0x90A30010,     # stw r5, 0x10(r3)  -> plus le périphérique
                 0x90AB0000,     # stw r5, 0(r11)    -> perdu
                 0x80DF2880]     # lwz r6, 0x2880(r31)
        found, calls = d.analyse(words, 0x82000000)
        self.assertEqual({f for f in found if not isinstance(f[4], tuple)},
                         {(True, 0x2888, 4, False, 3, True), (False, 0x2880, 4, False, 3, False)})
        self.assertEqual({r: {v[:3] for v in got if v[0] == "d"} for r, got in calls[0x82000010].items()},
                         {3: {("d", 0, False)}, 4: set(), 5: set(), 6: set(), 7: set(), 8: set(), 9: set(), 10: set()})

    def test_branches_et_boucle(self):
        self.assertEqual(self.ecrits([0x2F040000,     # cmpwi cr6, r4, 0
                                      0x419A000C,     # beq cr6, +12
                                      0x39632880,     # addi r11, r3, 0x2880
                                      0x48000008,     # b +8
                                      0x39632888,     # addi r11, r3, 0x2888
                                      0x90AB0000,     # stw r5, 0(r11) : les deux chemins
                                      0x4E800020]), {(0x2880, False), (0x2888, False)})
        loop = self.ecrits([0x39632880,               # addi r11, r3, 0x2880
                            0x90AB0000,               # stw r5, 0(r11)
                            0x396B0004,               # addi r11, r11, 4
                            0x4200FFF8,               # bdnz -8
                            0x4E800020])
        self.assertLessEqual({(0x2880, False), (0x2884, False), (0x2880, True)}, loop)
        self.assertLess(len(loop), 12)                # le pointeur qui avance est borné

    def test_pile_index_et_table_de_saut(self):
        self.assertEqual(self.ecrits([0x9421FFA0,     # stwu r1, -0x60(r1)
                                      0x90610050,     # stw r3, 0x50(r1)
                                      0x48000101,     # bl : r3 perdu
                                      0x81610050,     # lwz r11, 0x50(r1)
                                      0x90AB2880,     # stw r5, 0x2880(r11)
                                      0x4E800020]), {(0x2880, False)})
        self.assertEqual(self.ecrits([0x7D633214,     # add r11, r3, r6
                                      0x90AB2880, 0x4E800020]), {(0x2880, True)})
        self.assertEqual(self.ecrits([0x39632880,     # addi r11, r3, 0x2880
                                      0x7D8903A6,     # mtctr r12
                                      0x4E800420,     # bctr
                                      0x90AB0000,     # stw r5, 0(r11) : atteint par la table seulement
                                      0x4E800020]), {(0x2880, False)})

    def test_pointeur_passe_a_la_fonction_appelee(self):
        d = xd_device()
        code = {0x82000000: [0x38832880, 0x38600000, 0x480000F9, 0x4E800020],    # r4 = r3 + 0x2880 ; bl 0x82000100
                0x82000100: [0x90A40000, 0x4E800020]}                            # stw r5, 0(r4)
        def scan(block):
            return d.scan(lambda a, b: code[a], sorted(code), lambda a: a + 16, set(), self.LAYOUT, block)
        callee = scan(None)[0x82000100]
        self.assertEqual((callee["ecrit"], callee["recu"]), ({"RB_SURFACE_INFO"}, {4: {0x2880}}))
        self.assertEqual(d.device_registers(callee), [])    # r4 reçoit une adresse dans le périphérique, pas lui
        self.assertEqual(scan(lambda a: a < 0x82000100)[0x82000100]["ecrit"], set())

    def test_bloc_en_morceaux_et_roles_etablis(self):
        d = xd_device()
        block = d.d3d_block({"Swap": 0x82000000, "Resolve": 0x82600000})
        self.assertEqual([block(a) for a in (0x82008000, 0x825F8000, 0x82300000)], [True, True, False])
        layout, roles = d.hud_profile()
        self.assertEqual((layout["register_groups"][0], roles["Resolve"]), (10368 + 1088, 0x819CA3E0))
        found = {"Resolve": {"confidence": 0.9}, "Swap": {"confidence": 0.5}}
        keep = charge("xd_ghidra_roles", os.path.join(TOOLS, "ghidra", "xd_ghidra.py")).keep_roles
        self.assertEqual(list(keep(found, roles, 0)), ["Swap"])
        self.assertEqual(list(keep(found, roles, 0.85)), [])

    def parcours(self, code, **kw):
        return xd_device().scan(lambda a, b: code[a], sorted(code), lambda a: a + 0x100, set(), self.LAYOUT, **kw)

    def test_globale_et_champ(self):
        # 0x82000000 est un rôle : il range r3 dans la globale 0x83000000 ; 0x82000100 la relit.
        code = {0x82000000: [0x3D608300, 0x906B0000, 0x4E800020],
                0x82000100: [0x3D608300, 0x808B0000, 0x90A42880, 0x4E800020],    # stw r5, 0x2880(r4 = *globale)
                0x82000200: [0x81630010, 0x90AB2884, 0x4E800020]}                # stw r5, 0x2884(*(r3 + 0x10))
        scanned = self.parcours(code, devices={0x82000000}, block=lambda a: a < 0x82000100)
        self.assertEqual(scanned[0x82000100]["ecrit"], {"RB_SURFACE_INFO"})
        self.assertEqual(scanned[0x82000100]["origines"], {("g", 0x83000000)})
        self.assertEqual(scanned[0x82000200]["ecrit"], set())    # le champ d'un autre objet : possible seulement
        self.assertEqual(scanned[0x82000200]["possible"], {"RB_COLOR_INFO": {("f", ("r", 3), 0x10)}})
        # sans rôle qui l'établisse, la globale reste un pointeur quelconque, mais l'écriture est listée
        alone = self.parcours(code, block=lambda a: False)
        self.assertEqual(alone[0x82000100]["possible"], {"RB_SURFACE_INFO": {("g", 0x83000000)}})

    def test_champ_pris_pour_peripherique_par_un_role(self):
        code = {0x82000000: [0x80630010, 0x48000101, 0x81630000, 0x4E800020],    # r3 = *(r3+0x10) ; bl rôle
                0x82000100: [0x4E800020]}
        code[0x82000000] = [0x83E30010, 0x90BF2880, 0x7FE3FB78, 0x480000F5, 0x4E800020]    # r31 ; stw ; mr r3, r31 ; bl
        scanned = self.parcours(code, devices={0x82000100}, block=lambda a: a >= 0x82000100)
        self.assertEqual(scanned[0x82000000]["ecrit"], {"RB_SURFACE_INFO"})

    def test_peripherique_renvoye(self):
        # 0x82000000 (rôle) renvoie le périphérique : l'appelant écrit dans son retour.
        code = {0x82000000: [0x7C641B78, 0x7C832378, 0x4E800020],                # mr r4, r3 ; mr r3, r4 ; blr
                0x82000100: [0x4BFFFF01, 0x90A32880, 0x4E800020]}
        scanned = self.parcours(code, devices={0x82000000}, block=lambda a: a < 0x82000100)
        self.assertEqual(scanned[0x82000100]["ecrit"], {"RB_SURFACE_INFO"})
        self.assertEqual(scanned[0x82000100]["origines"], {("c", 0x82000000)})

    def test_appel_indirect(self):
        # lis r11 ; addi r11 ; mtctr r11 ; bctrl vers 0x82000100, puis bctrl de cible inconnue
        code = {0x82000000: [0x3D608200, 0x396B0100, 0x7D6903A6, 0x4E800421, 0x4E800020],
                0x82000100: [0x90A32888, 0x4E800020],
                0x82000200: [0x7D8903A6, 0x4E800421, 0x4E800020]}
        scanned = self.parcours(code)
        self.assertIn(0x82000100, scanned[0x82000000]["appels"])
        self.assertFalse(scanned[0x82000000]["indirects"])
        self.assertEqual(scanned[0x82000200]["indirects"], {0x82000204})

    def test_table_de_decalages(self):
        table = {0x83000000: 0x2888, 0x83000004: 0x2880, 0x83000008: 0x82000000}
        constant = lambda at, size: table.get(at) if size == 4 else None
        # lis r11, 0x8300 ; lwzx r10, r11, r6 ; stwx r5, r3, r10
        code = {0x82000000: [0x3D608300, 0x7D4B302E, 0x7CA3512E, 0x4E800020]}
        scanned = self.parcours(code, constant=constant)
        self.assertEqual(scanned[0x82000000]["ecrit"], {"RB_SURFACE_INFO", "RB_DEPTH_INFO"})
        # table illisible : décalage inconnu, dit comme tel
        code = {0x82000000: [0x81460000, 0x7CA3512E, 0x4E800020]}    # lwz r10, 0(r6) ; stwx r5, r3, r10
        self.assertTrue(self.parcours(code)[0x82000000]["decalage_inconnu"])

    def test_code_non_atteint_et_chemin_inconnu(self):
        code = {0x82000000: [0x4E800020, 0x90AB2880, 0x4E800020],    # après blr : rien ne mène au stw
                # beq +8 : r11 = 0x83000000 d'un seul côté, inconnu de l'autre
                0x82000100: [0x41820008, 0x3D608300, 0x90AB2880, 0x4E800020]}
        scanned = self.parcours(code)
        for a in code:
            self.assertIn("RB_SURFACE_INFO", scanned[a]["possible"], hex(a))

    def test_constante_gardee_a_cote_de_l_inconnu(self):
        # r11 = 0 d'un côté, argument + 1 de l'autre : (r11 + 0xA21) * 4 garde 0x2884 (SetRenderTarget du Dashboard).
        words = [0x2F040000,     # cmpwi cr6, r4, 0
                 0x39600000,     # li r11, 0
                 0x419A0008,     # beq +8
                 0x39640001,     # addi r11, r4, 1
                 0x394B0A21,     # addi r10, r11, 0xA21
                 0x554A103A,     # slwi r10, r10, 2
                 0x7CAA192E,     # stwx r5, r10, r3
                 0x4E800020]
        self.assertIn((0x2884, False), self.ecrits(words))

    def test_pointeur_perdu_reste_une_ecriture_possible(self):
        # Pointeur aligné par masque, puis inconnu + constante : la base n'est plus suivie, l'écriture reste signalée.
        masque = [0x556B0036,     # clrrwi r11, r11, 4
                  0x90AB2884,     # stw r5, 0x2884(r11)
                  0x4E800020]
        somme = [0x39402884,     # li r10, 0x2884
                 0x7D4B5214,     # add r10, r11, r10
                 0x90AA0000,     # stw r5, 0(r10)
                 0x4E800020]
        for words in (masque, somme):
            with self.subTest(words=words):
                found = xd_device().analyse(words, 0x82000000)[0]
                self.assertIn((0x2884, ("?", None)), {(off, origin) for store, off, _, _, origin, _ in found if store})

    def test_fonctions_edram_et_rapport(self):
        d = xd_device()
        code = {0x82000000: [0x90832888, 0x4E800020], 0x82000100: [0x4BFFFF01, 0x4E800020],    # bl 0x82000000
                0x82100000: [0x90832888, 0x4E800020]}
        scanned = self.parcours(code, block=d.d3d_block({"Swap": 0x82000100}))
        users = d.edram_users(scanned)
        self.assertEqual((sorted(users), sorted(d.edram_maybe(scanned))), ([0x82000000], [0x82100000]))
        report = d.edram_report("jeu", scanned, {}, users)
        self.assertIn("| sub_82000000 | `82000000` | RB_DEPTH_INFO | - | sub_82000100 |", report)
        self.assertIn("| sub_82100000 | `82100000` | RB_DEPTH_INFO | r3 à l'entrée |", report)


class Ghidra(unittest.TestCase):
    def test_debuts_du_code_genere(self):
        g = charge("xd_ghidra", os.path.join(TOOLS, "ghidra", "xd_ghidra.py"))
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "xdgame_init.cpp"), "w") as f:
                f.write("PPCFuncMapping m[] = {\n\t{ 0x82000010, sub_82000010 },\n\t{ 0x82000000, xstart },\n};\n")
            self.assertEqual(g.generated_starts(d), [0x82000000, 0x82000010])
            self.assertEqual(g.generated_starts(lambda: d), [0x82000000, 0x82000010])
    def test_dossiers_du_code_genere(self):
        g = charge("xd_ghidra", os.path.join(TOOLS, "ghidra", "xd_ghidra.py"))
        self.assertTrue(os.path.isfile(os.path.join(g.DASH, "dash_manifest.toml")))
        self.assertTrue(os.path.isfile(os.path.join(g.DASH, "avatar", "avatar_manifest.toml")))

    def test_roles_d_un_jeu(self):
        """Rôle sûr = nom ; sous le seuil = commentaire seul ; adresse de references.toml reprise si l'analyse ne l'a pas."""
        g = charge("xd_ghidra", os.path.join(TOOLS, "ghidra", "xd_ghidra.py"))
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "analysis.json"), "w") as f:
                json.dump({"roles": {"Swap": {"addr": "0x82000010", "confidence": 1.0},
                                     "Clear": {"addr": "0x82000020", "confidence": 0.3}}}, f)
            r = g.role_entries(d, {"Swap": 0x82000010, "Resolve": 0x82000030}, 0.85)
        self.assertEqual({a: n for a, (n, _) in r.items()}, {0x82000010: "Swap", 0x82000020: "", 0x82000030: "Resolve"})
        self.assertIn("candidat Clear", r[0x82000020][1])


if __name__ == "__main__":
    unittest.main()
