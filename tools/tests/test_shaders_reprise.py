"""dash_shaders.batch : reprise (spv déjà produit sauté) et mémoire des échecs (même entrée + même outil)."""
import os
import stat
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import dash_shaders as ds  # noqa: E402


def script(chemin, corps):
    os.makedirs(os.path.dirname(chemin), exist_ok=True)
    with open(chemin, "w") as f:
        f.write("#!/bin/sh\n" + corps)
    os.chmod(chemin, os.stat(chemin).st_mode | stat.S_IEXEC)


class Reprise(unittest.TestCase):
    def test_reprise_et_memoire_des_echecs(self):
        with tempfile.TemporaryDirectory() as t:
            root, src, out, compte = f"{t}/root", f"{t}/src", f"{t}/out", f"{t}/compte"
            # faux XenosRecomp : échoue (signal) sur *_PS.bin dont le nom commence par BAD, sinon écrit le HLSL ; compte les appels
            script(f"{root}/build/XenosRecomp/XenosRecomp",
                   f'echo x >> {compte}\ncase "$1" in *BAD*) kill -BUS $$;; esac\necho hlsl > "$2"\n')
            # faux dxc : dernier argument -Fo <fichier> -> écrit le spv
            script(f"{root}/thirdparty/dxc-bin/bin/x64/dxc-linux", 'for a; do prev=$last; last=$a; done\necho spv > "$last"\n')
            os.makedirs(f"{root}/XenosRecomp")
            os.makedirs(f"{src}/ui")
            for n in ("0001_PS", "BAD2_PS"):
                with open(f"{src}/ui/{n}.bin", "wb") as f:
                    f.write(n.encode())
            f1 = ds.batch(src, out, root, log=lambda m: None)
            self.assertEqual([x[0] for x in f1], ["BAD2_PS"])
            premier = len(open(compte).read().split())
            f2 = ds.batch(src, out, root, log=lambda m: None)
            self.assertEqual([x[0] for x in f2], ["BAD2_PS"])           # échec rappelé, non retenté
            self.assertEqual(len(open(compte).read().split()), premier)  # aucun nouvel appel
            # l'entrée change : retentée
            with open(f"{src}/ui/BAD2_PS.bin", "wb") as f:
                f.write(b"autre")
            ds.batch(src, out, root, log=lambda m: None)
            self.assertEqual(len(open(compte).read().split()), premier + 1)


if __name__ == "__main__":
    unittest.main()
