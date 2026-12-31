# SPDX-License-Identifier: GPL-3.0-or-later
"""Test de l'AppImage construite sous weston headless + RADV : `--no-fullscreen --checklist`, journal de session, enregistrement du capteur.

Vérifie ce que le Deck a pris en défaut le 15/12 : argument inconnu qui arrête la lecture d'AppRun, `--checklist` seul sans enregistrement.
Les données sont une copie de celles de l'utilisateur (jamais modifiées) ; HOME, journaux et enregistrements sont dans un dossier temporaire.
usage : tools/radv_appimage.py [--appimage f] [--data dossier-version] [--secs N] [--out f.png]   (xd radv-appimage)
Sortie 0 = tous les contrôles passent ; 1 = au moins un échec ; 2 = prérequis absent.
"""
import argparse
import glob
import os
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import banc  # noqa: E402
import radv  # noqa: E402

RACINE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION = "2.0.13604.0"


def appimage_par_défaut():
    for c in (os.path.join(RACINE, "out/appimage/XenonDash-Kinect.AppImage"),
              os.path.join(RACINE.split(os.sep + os.path.join(".claude", "worktrees") + os.sep)[0], "out/appimage/XenonDash-Kinect.AppImage")):
        if os.path.exists(c):
            return c
    return None


def contrôles(session, records, vivant, plantage):
    """[(libellé, ok)] d'après le journal de session (texte), les fichiers d'enregistrement et l'état du processus."""
    return [
        ("journal de session écrit", bool(session)),
        ("argument inconnu --no-fullscreen conservé pour le Dashboard", "arguments : --no-fullscreen" in session),
        ("--checklist reconnu (consigne affichée)", "XenonDash --checklist : ouvrir Tuner" in session),
        ("dossier d'enregistrement du capteur créé", bool(records)),
        ("Dashboard toujours vivant à la fin de l'attente", vivant),
        ("aucun plantage dans le journal", not plantage),
    ]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--appimage", default=appimage_par_défaut())
    ap.add_argument("--data", default=os.path.expanduser(f"~/.local/share/xenondash/{VERSION}"), help="données importées à copier")
    ap.add_argument("--secs", type=int, default=90, help="attente avant capture (1er lancement : écran encore noir à 60 s)")
    ap.add_argument("-v", "--verbeux", action="store_true", help="toujours afficher la fin du journal de session")
    ap.add_argument("--args", default="--no-fullscreen --checklist", help="arguments de l'AppImage (défaut : --no-fullscreen --checklist ; les contrôles du journal valent pour ce défaut)")
    ap.add_argument("--env", action="append", default=[], help="K=V ajouté à l'environnement de l'AppImage")
    ap.add_argument("--out", help="copie de la capture PNG")
    a = ap.parse_args()
    if not a.appimage or not os.path.exists(a.appimage):
        print("AppImage absente (tools/xd appimage)", file=sys.stderr)
        return 2
    if not os.path.exists(os.path.join(a.data, ".ready")):
        print(f"données absentes ou non importées : {a.data}", file=sys.stderr)
        return 2
    if not radv.prêt():
        radv.installe()

    tmp = tempfile.mkdtemp(prefix="xdradvai-", dir=os.path.join(RACINE, "work") if os.path.isdir(os.path.join(RACINE, "work")) else None)
    rt = tempfile.mkdtemp(prefix="xdradv-", dir="/run/user/%d" % os.getuid() if os.path.isdir("/run/user/%d" % os.getuid()) else None)
    os.chmod(rt, 0o700)
    lancés, résultat, png = [], 2, None
    try:
        données = os.path.join(tmp, "data")
        shutil.copytree(a.data, os.path.join(données, VERSION), symlinks=True, copy_function=banc.copie_creuse)
        home = os.path.join(tmp, "home")
        os.makedirs(os.path.join(home, "tmp"))
        socket = "wl-xdradvai"
        w = radv.RACINE_PKG
        base = dict(os.environ, XDG_RUNTIME_DIR=rt)

        def démarre(argv, env, log):
            p = subprocess.Popen(argv, env=env, stdout=open(os.path.join(tmp, log), "wb"), stderr=subprocess.STDOUT, start_new_session=True)
            lancés.append(p)
            return p

        # --debug : sans lui weston-screenshooter est refusé en silence et la capture est un PNG transparent (affiché blanc).
        démarre([os.path.join(w, "usr/bin/weston"), "--backend=headless", "--renderer=gl", f"--socket={socket}", "--width=1280",
                 "--height=720", "--shell=kiosk-shell.so", "--debug"], dict(base, **radv._env_weston()), "weston.log")
        radv._attend(lambda: os.path.exists(os.path.join(rt, socket)), 20, "weston")
        env = dict(base, WAYLAND_DISPLAY=socket, SDL_VIDEODRIVER="wayland", VK_ICD_FILENAMES=radv.ICD_RADV, HOME=home, TMPDIR=os.path.join(home, "tmp"),
                   XENONDASH_DATA=données, APPIMAGE_EXTRACT_AND_RUN="1", DASH_AUDIO="nop", XENONDASH_CHECKLIST_RECORD_N="60",
                   **radv._env_presentation())
        env.update(e.partition("=")[::2] for e in a.env)
        env.pop("DISPLAY", None)
        dash = démarre([a.appimage, *shlex.split(a.args)], env, "appimage.out")
        print(f"radv-appimage : {os.path.basename(a.appimage)} pid {dash.pid}, attente {a.secs} s")
        time.sleep(a.secs)
        vivant = dash.poll() is None
        subprocess.run([os.path.join(w, "usr/bin/weston-screenshooter")], cwd=tmp, capture_output=True, timeout=30,
                       env=dict(base, WAYLAND_DISPLAY=socket, **radv._env_weston()))
        shots = sorted(glob.glob(os.path.join(tmp, "wayland-screenshot-*.png")))
        if shots:
            png = a.out or os.path.join(RACINE, "work", "radv_appimage.png")
            os.makedirs(os.path.dirname(png), exist_ok=True)
            shutil.copy(shots[-1], png)
        logs = os.path.join(données, "logs")
        session = ""
        for f in sorted(glob.glob(os.path.join(logs, "xenondash-*.log"))):
            session += open(f, errors="replace").read()
        with open(os.path.join(RACINE, "work", "radv_appimage.log"), "w") as f:
            f.write(session)
        records = [d for d in glob.glob(os.path.join(logs, "records", "*")) if os.path.isdir(d)]
        plantage = any(m in session for m in ("FATAL", "[critical]", "Segmentation fault", "trace de plantage"))
        res = contrôles(session, records, vivant, plantage)
        for lib, ok in res:
            print(("  ✓ " if ok else "  ✗ ") + lib)
        if not all(ok for _, ok in res) or a.verbeux:
            print("--- fin du journal de session ---")
            print("\n".join(session.splitlines()[-25:]))
        print(f"capture : {png}" if png else "capture : échec")
        résultat = 0 if all(ok for _, ok in res) else 1
    finally:
        for p in reversed(lancés):
            if p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
        for p in lancés:
            try:
                p.wait(timeout=15)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
        shutil.rmtree(rt, ignore_errors=True)
        shutil.rmtree(tmp, ignore_errors=True)
    return résultat


if __name__ == "__main__":
    sys.exit(main())
