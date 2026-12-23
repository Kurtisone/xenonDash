# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests de tools/appimage/kinect_access.sh (accès au capteur Kinect sans règle udev) SANS matériel ni root.

Lancer : python3 -m unittest tools/tests/test_kinect_access.py   (depuis la racine du dépôt)
Faux sysfs (XENONDASH_KINECT_SYSFS) et faux /dev/bus/usb (XENONDASH_KINECT_DEVFS, fichiers 0444) ; l'élévation est remplacée par
`env PATH=<faux outils>:...` (XENONDASH_KINECT_ELEVATE) où setfacl/getfacl factices rendent le nœud écrivable et notent l'ACL ;
un processus nommé `xdgame` tient lieu de jeu XenonDash pour le veilleur. Variable XD_TEST_TMP : dossier temporaire.
"""
import os
import shutil
import subprocess
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(os.path.dirname(HERE), "appimage", "kinect_access.sh")

def rd(path):
    with open(path) as f:
        return f.read()


FAKE_SETFACL = """#!/bin/sh
# setfacl -m u:<uid>:rw <nœud>
[ "$1" = -m ] || exit 2
chmod 0666 "$3" && echo "user:${2#u:}-" > "$3.acl"
"""
FAKE_GETFACL = """#!/bin/sh
# getfacl -cpn <nœud>
eval "n=\\${$#}"
[ -f "$n.acl" ] && cat "$n.acl"
exit 0
"""


class KinectAccess(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.mkdtemp(prefix="xd-kinect-", dir=os.environ.get("XD_TEST_TMP"))
        self.sysfs = os.path.join(self.t, "sys")
        self.devfs = os.path.join(self.t, "dev")
        self.run = os.path.join(self.t, "run")
        self.bin = os.path.join(self.t, "bin")
        for d in (self.sysfs, self.devfs, self.run, self.bin):
            os.makedirs(d)
        for name, body in (("setfacl", FAKE_SETFACL), ("getfacl", FAKE_GETFACL)):
            p = os.path.join(self.bin, name)
            with open(p, "w") as f:
                f.write(body)
            os.chmod(p, 0o755)
        self.procs = []

    def tearDown(self):
        for p in self.procs:
            p.kill()
            p.wait()
        pidf = os.path.join(self.run, "xenondash-kinect-watch.pid")   # veilleur encore vivant (essai interrompu)
        if os.path.isfile(pidf):
            subprocess.run(["kill", rd(pidf).strip()], stderr=subprocess.DEVNULL, check=False)
        shutil.rmtree(self.t, ignore_errors=True)

    def plug(self, slot, pid, bus, dev):
        d = os.path.join(self.sysfs, slot)
        os.makedirs(d, exist_ok=True)
        for k, v in (("idVendor", "045e"), ("idProduct", pid), ("busnum", str(bus)), ("devnum", str(dev))):
            with open(os.path.join(d, k), "w") as f:
                f.write(v + "\n")
        node = os.path.join(self.devfs, f"{bus:03d}", f"{dev:03d}")
        os.makedirs(os.path.dirname(node), exist_ok=True)
        with open(node, "w"):
            pass
        os.chmod(node, 0o444)
        return node

    def sh(self, *args, **env):
        e = {k: v for k, v in os.environ.items() if not k.startswith("XENONDASH_") and k not in ("DISPLAY", "WAYLAND_DISPLAY")}
        e.update(XENONDASH_KINECT_SYSFS=self.sysfs, XENONDASH_KINECT_DEVFS=self.devfs, XDG_RUNTIME_DIR=self.run,
                 XDG_CONFIG_HOME=os.path.join(self.t, "config"), XENONDASH_KINECT_LOG=os.path.join(self.t, "kinect.log"),
                 XENONDASH_KINECT_ELEVATE=f"env PATH={self.bin}:{os.environ['PATH']}", XENONDASH_KINECT_GRACE="2")
        e.update(env)
        return subprocess.run(["sh", SCRIPT, *args], env=e, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)

    def fake_game(self):
        exe = os.path.join(self.t, "xdgame")
        shutil.copy(shutil.which("sleep"), exe)
        p = subprocess.Popen([exe, "120"])
        self.procs.append(p)
        return p

    def test_absent(self):
        r = self.sh("ensure")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("non branché", r.stderr)

    def test_already_accessible(self):
        n = self.plug("1-1", "02ae", 1, 5)
        os.chmod(n, 0o666)
        r = self.sh("ensure")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("OK", r.stderr)

    def test_refused_asked_once_per_session(self):
        self.plug("1-1", "02ae", 1, 5)
        r = self.sh("ensure", XENONDASH_KINECT_ANSWER="no")
        self.assertEqual(r.returncode, 1)
        self.assertIn("démarre SANS capteur", r.stderr)
        r = self.sh("ensure", XENONDASH_KINECT_ANSWER="yes")   # même session, mêmes nœuds : pas de nouvelle demande
        self.assertEqual(r.returncode, 1)
        self.assertIn("refusé plus tôt", r.stderr)

    def test_nobody_to_ask(self):
        self.plug("1-1", "02ae", 1, 5)
        r = self.sh("ensure")   # ni fenêtre ni terminal
        self.assertEqual(r.returncode, 1)
        self.assertIn("Aucune fenêtre ni terminal", r.stderr)

    def test_acl_watcher_and_replug(self):
        # le veilleur ne s'arrête que sans processus XenonDash de l'utilisateur : un vrai Dashboard ouvert fausserait la fin du test
        if subprocess.run(["pgrep", "-U", str(os.getuid()), "-x", "dash|avatar|biometric|xdgame|AppRun"], capture_output=True).returncode == 0:
            self.skipTest("un processus XenonDash tourne (Dashboard ou jeu)")
        game = self.fake_game()
        nodes = [self.plug("1-1", "02b0", 1, 4), self.plug("1-1.1", "02ad", 1, 5), self.plug("1-1.2", "02ae", 1, 6)]
        r = self.sh("ensure", XENONDASH_KINECT_ANSWER="yes")
        self.assertEqual(r.returncode, 0, r.stderr + rd(os.path.join(self.t, "kinect.log")))
        for n in nodes:
            self.assertTrue(os.access(n, os.W_OK), n)
            self.assertIn(f"user:{os.getuid()}:rw", rd(n + ".acl"))
        self.assertEqual(self.sh("check").returncode, 0)
        self.assertIn("veilleur root : actif", self.sh("check").stdout)
        # rebranchement de la caméra : nouveau numéro de périphérique, nœud neuf sans ACL
        shutil.rmtree(os.path.join(self.sysfs, "1-1.2"))
        new = self.plug("1-1.2", "02ae", 1, 9)
        for _ in range(50):
            if os.access(new, os.W_OK):
                break
            time.sleep(0.1)
        self.assertTrue(os.access(new, os.W_OK), "ACL non reposée après rebranchement")
        # relance du Dashboard pendant la session : aucune demande (le veilleur s'en charge)
        r = self.sh("ensure")
        self.assertEqual(r.returncode, 0, r.stderr)
        # fin de session : plus de processus XenonDash -> le veilleur s'arrête après le délai de grâce
        game.kill()
        game.wait()
        for _ in range(80):
            if "veilleur root : aucun" in self.sh("check").stdout:
                break
            time.sleep(0.1)
        self.assertIn("veilleur root : aucun", self.sh("check").stdout)
        self.assertIn("veilleur root arrêté", rd(os.path.join(self.t, "kinect.log")))

    def test_modes(self):
        self.plug("1-1", "02ae", 1, 5)
        r = self.sh("ensure", XENONDASH_KINECT_ACCESS="none")
        self.assertEqual(r.returncode, 0)
        self.assertIn("désactivée", r.stderr)
        r = self.sh("ensure", XENONDASH_KINECT_ACCESS="udev", XENONDASH_KINECT_ANSWER="yes")
        self.assertEqual(r.returncode, 1)
        self.assertIn("Mode udev", r.stderr)
        r = self.sh("ensure", XENONDASH_KINECT_ANSWER="never")
        self.assertEqual(r.returncode, 1)
        self.assertEqual(rd(os.path.join(self.t, "config", "xenondash", "kinect-access")).strip(), "none")
        r = self.sh("ensure")   # préférence enregistrée
        self.assertIn("désactivée", r.stderr)
        r = self.sh("ensure", DASH_KINECT="0")
        self.assertEqual(r.returncode, 0)

    def test_install_udev(self):
        rules = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tools", "kinect", "60-xenondash-kinect.rules")
        d = os.path.join(self.t, "rules.d")
        r = self.sh("install-udev", rules, XENONDASH_KINECT_UDEV_DIR=d)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(rd(os.path.join(d, "60-xenondash-kinect.rules")).strip(), rd(rules).strip())
        r = self.sh("uninstall-udev", XENONDASH_KINECT_UDEV_DIR=d)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(os.path.exists(os.path.join(d, "60-xenondash-kinect.rules")))


if __name__ == "__main__":
    unittest.main()
