"""dash_shaders : extraction des conteneurs ; batch : reprise d'une génération coupée et mémoire des échecs, sans jamais garder la sortie d'un autre outil."""
import os
import stat
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import dash_shaders as ds  # noqa: E402


def script(chemin, corps):
    os.makedirs(os.path.dirname(chemin), exist_ok=True)
    with open(chemin, "w") as f:
        f.write("#!/bin/sh\n" + corps)
    os.chmod(chemin, os.stat(chemin).st_mode | stat.S_IEXEC)


def lit(chemin):
    with open(chemin) as f:
        return f.read()


class Reprise(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.t = t.name
        self.root, self.src, self.out, self.compte = (os.path.join(self.t, n) for n in ("root", "src", "out", "compte"))
        self.outil("A")
        # faux dxc : écrit le HLSL reçu et son modèle dans le fichier qui suit -Fo
        script(f"{self.root}/thirdparty/dxc-bin/bin/x64/dxc-linux",
               'm=normal\nfor a; do h=$p; p=$last; last=$a; [ "$a" = -enable-16bit-types ] && m=ngpu; done\n{ cat "$h"; echo $m; } > "$last"\n')
        os.makedirs(f"{self.root}/XenosRecomp")
        os.makedirs(f"{self.src}/ui")
        self.ecrit("0001_PS")
        self.ecrit("BAD2_PS")

    def outil(self, version):
        """Faux XenosRecomp : échoue (signal) sur les .bin BAD*, sinon écrit sa version ; compte ses appels."""
        script(f"{self.root}/build/XenosRecomp/XenosRecomp",
               f'echo x >> {self.compte}\ncase "$1" in *BAD*) kill -BUS $$;; esac\necho {version} > "$2"\n')

    def ecrit(self, nom, contenu=None):
        with open(f"{self.src}/ui/{nom}.bin", "wb") as f:
            f.write(contenu or nom.encode())

    def batch(self, **options):
        """(noms en échec, nombre d'appels de XenosRecomp)"""
        avant = len(lit(self.compte).split()) if os.path.exists(self.compte) else 0
        echecs = ds.batch(self.src, self.out, self.root, log=lambda m: None, **options)
        return [e[0] for e in echecs], len(lit(self.compte).split()) - avant

    def test_reprise_et_memoire_des_echecs(self):
        self.assertEqual(self.batch(), (["BAD2_PS"], 2))
        self.assertEqual(self.batch(), (["BAD2_PS"], 0))    # traduit gardé, échec rappelé sans nouvel essai
        self.ecrit("BAD2_PS", b"autre")
        self.assertEqual(self.batch(), (["BAD2_PS"], 1))    # l'entrée change : retentée
        self.ecrit("0003_VS")
        self.assertEqual(self.batch(), (["BAD2_PS"], 1))    # seul le nouveau est traduit

    def test_coupure(self):
        self.batch()
        memo = f"{self.out}/memo.jsonl"
        lignes = lit(memo).splitlines(keepends=True)
        with open(memo, "w") as f:      # arrêt pendant l'écriture du dernier résultat
            f.write("".join(lignes)[:-5])
        self.assertEqual(self.batch(), (["BAD2_PS"], 1))
        self.assertEqual(self.batch(), (["BAD2_PS"], 0))
        os.remove(f"{self.out}/ui_0001_PS.spv")
        self.assertEqual(self.batch(), (["BAD2_PS"], 1))

    def test_outil_change(self):
        self.batch()
        self.outil("B")
        self.assertEqual(self.batch(), (["BAD2_PS"], 2))
        self.assertEqual(lit(f"{self.out}/ui_0001_PS.spv"), "B\nnormal\n")

    def test_mode_ngpu(self):
        """Le même .bin traduit en mode normal puis NGPU dans le même dossier (VS à export mémoire du cadre Kinect)."""
        self.batch()
        self.assertEqual(self.batch(ngpu=True), (["BAD2_PS"], 2))
        self.assertEqual(lit(f"{self.out}/ui_0001_PS.spv"), "A\nngpu\n")

    def test_translate_ngpu_apres_normal(self):
        """generate_part : tous les shaders, puis la liste NGPU vers la même sortie ; la seconde traduction l'emporte."""
        bins = os.path.join(self.t, "bins")
        os.makedirs(bins)
        conteneur = struct.pack(">IIIIII", 0x102A1101, 0x40, 8, 0, 0, 0) + struct.pack(">I", 0x30) + bytes(0x14) + struct.pack(">II", 0, 8) + bytes(8)
        with open(f"{bins}/92000000_VS.bin", "wb") as f:
            f.write(conteneur + b"microcod")
        sortie = os.path.join(self.t, "sortie")
        with mock.patch.object(ds, "xxh3", lambda d: 0x1234), mock.patch("builtins.print"):
            for ngpu, attendu in ((False, "normal"), (True, "ngpu")):
                self.assertEqual(ds.translate(bins, sortie, self.root, log=lambda m: None, ngpu=ngpu), (1, []))
                self.assertEqual(lit(f"{sortie}/{0x1234:016X}.spv"), f"A\n{attendu}\n")
        self.assertTrue(all(os.path.isdir(d) for d in ds.dossiers_travail(sortie)))


class Extraction(unittest.TestCase):
    """dash_shaders.extract : conteneurs à toute adresse (BiometricSetup.xex en range à des adresses impaires)."""

    def extrait(self, data, base=0x92000000):
        with tempfile.TemporaryDirectory() as t, mock.patch("d3d_match.Image", return_value=mock.Mock(data=bytes(data), base=base)):
            n = ds.extract("image", t)
            noms = {}
            for nom in os.listdir(t):
                with open(os.path.join(t, nom), "rb") as f:
                    noms[nom] = f.read()
        self.assertEqual(n, len(noms))
        return noms

    @staticmethod
    def conteneur(marque, octet):
        """En-tête de 0x30 octets (partie physique de 16 octets), sans contenu Microsoft."""
        c = bytearray(0x30) + bytes([octet]) * 16
        struct.pack_into(">III", c, 0, 0x102A1100 | marque, 0x30, 16)
        struct.pack_into(">I", c, 0x18, 0x24)
        return bytes(c)

    def test_adresses_alignees_et_impaires(self):
        d = bytearray(0x400)
        for adresse, marque in ((0x40, 0), (0x101, 1), (0x1A2, 0x10), (0x243, 0x11)):
            c = self.conteneur(marque, marque + 1)
            d[adresse:adresse + len(c)] = c
        noms = self.extrait(d)
        self.assertEqual(sorted(noms), ["92000040_PS.bin", "92000101_VS.bin", "920001A2_PS.bin", "92000243_VS.bin"])
        self.assertEqual(noms["92000101_VS.bin"], self.conteneur(1, 2))
        self.assertEqual(noms["92000243_VS.bin"][:4], b"\x10\x2a\x11\x01")  # marque de dashnui.xex ramenée à celle que XenosRecomp connaît

    def test_faux_conteneurs_et_fin_d_image(self):
        d = bytearray(0x200)
        d[0x21:0x24] = b"\x10\x2a\x11"  # marque sans taille valable
        d[0x1A0:0x1A0 + 0x30] = self.conteneur(0, 1)[:0x30]
        d += self.conteneur(1, 1)[:0x20]  # tronqué par la fin de l'image
        self.assertEqual(sorted(self.extrait(d)), ["920001A0_PS.bin"])


if __name__ == "__main__":
    unittest.main()
