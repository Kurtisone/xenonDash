#!/usr/bin/env python3
"""Banc RADV : le Dashboard sous un weston headless (GPU réel, aucun affichage) ; audio réel capturé par un PulseAudio privé.

Rien n'est installé sur le système ni lancé en service : weston et pulseaudio sont extraits (Arch, paquets officiels vérifiés par
gpgv) dans ~/.cache/xenondash/radv, démarrés pour la durée de la commande, puis arrêtés. Aucun son ne sort de la machine : la
sortie audio de dash va dans un puits nul dont on enregistre le moniteur (WAV, analysé : niveau par seconde).
Mesures : RSS, fils les plus actifs (CPU), capture PNG. Pilotage : mode session (`radv.py sess start|pad|shot|cpu|grep|stop`, manette virtuelle
DASH_TEST_PAD_FIFO, pour un jeu : parcours manette sous weston + RADV) ; sinon pas de pilotage (banc.py : Xvfb + lavapipe).
"""
import argparse
import array
import errno
import glob
import json
import math
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import urllib.request
import wave

from banc import etat_xam

PAQUETS = ["weston", "libinput", "libevdev", "mtdev", "libwacom", "seatd", "libunwind", "lua", "libgudev", "pulseaudio"]
CACHE = os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "xenondash", "radv")
RACINE_PKG = os.path.join(CACHE, "root")
ICD_RADV = "/usr/share/vulkan/icd.d/radeon_icd.json"
KEYRING = "/usr/share/pacman/keyrings/archlinux.gpg"


def erreur(msg):
    sys.exit(f"radv : {msg}")


def prêt():
    return os.path.exists(os.path.join(RACINE_PKG, "usr/bin/weston")) and os.path.exists(os.path.join(RACINE_PKG, "usr/bin/pulseaudio"))


def _urls(db):
    """URL des paquets à télécharger (dépendances non installées comprises) : pacman -Sp, sans root, sur une copie de la base."""
    r = subprocess.run(["pacman", "--dbpath", db, "-Sp", "--noconfirm"] + PAQUETS, capture_output=True, text=True)
    urls = [l.strip() for l in r.stdout.splitlines() if l.startswith(("http://", "https://", "file://"))]
    if r.returncode or not urls:
        erreur("pacman -Sp a échoué (base de paquets absente ? ce banc suppose Arch) : " + r.stderr.strip()[:300])
    return urls


def installe():
    """Télécharge, vérifie (signature) et extrait weston + pulseaudio dans CACHE (idempotent)."""
    if not shutil.which("pacman") or not shutil.which("bsdtar"):
        erreur("pacman et bsdtar requis (Arch) ; sinon installer weston et pulseaudio à la main et lancer sans ce banc")
    pk = os.path.join(CACHE, "pkgs")
    db = os.path.join(CACHE, "db")
    os.makedirs(pk, exist_ok=True)
    shutil.rmtree(db, ignore_errors=True)
    os.makedirs(db)
    for sous in ("sync", "local"):  # copie : pacman -Sp écrit un verrou, jamais dans /var/lib/pacman
        shutil.copytree(os.path.join("/var/lib/pacman", sous), os.path.join(db, sous), symlinks=True)
    gpgv = shutil.which("gpgv") if os.path.exists(KEYRING) and shutil.which("gpg") else None
    keyring = os.path.join(CACHE, "archlinux.kbx")
    if gpgv:  # le trousseau de pacman est en ASCII-armor : gpgv veut du binaire (homedir gpg temporaire, pas de ~/.gnupg)
        with tempfile.TemporaryDirectory() as h:
            r = subprocess.run(["gpg", "--homedir", h, "--dearmor"], input=open(KEYRING, "rb").read(), capture_output=True)
        if r.returncode or not r.stdout:
            erreur("conversion du trousseau pacman impossible : " + r.stderr.decode()[:200])
        open(keyring, "wb").write(r.stdout)
    if not gpgv:
        print("radv : gpgv ou trousseau pacman absent, signatures NON vérifiées")
    urls = _urls(db)
    for u in urls:
        nom = u.rsplit("/", 1)[1]
        dest = os.path.join(pk, nom)
        if not os.path.exists(dest):
            if u.startswith("file://"):
                shutil.copy2(u[7:], dest)
            else:
                u = u.replace("http://", "https://", 1)
                print(f"radv : téléchargement {nom}")
                urllib.request.urlretrieve(u, dest + ".part")
                if gpgv:
                    urllib.request.urlretrieve(u + ".sig", dest + ".sig")
                    ok = subprocess.run([gpgv, "--keyring", keyring, dest + ".sig", dest + ".part"], capture_output=True)
                    if ok.returncode:
                        os.remove(dest + ".part")
                        erreur(f"signature invalide : {nom} : " + ok.stderr.decode()[-200:])
                os.replace(dest + ".part", dest)
    shutil.rmtree(RACINE_PKG, ignore_errors=True)
    os.makedirs(RACINE_PKG)
    voulus = {u.rsplit("/", 1)[1] for u in urls}
    for f in sorted(glob.glob(os.path.join(pk, "*.pkg.tar.zst"))):
        if os.path.basename(f) not in voulus:       # version précédente : mêlée à la nouvelle, weston chargeait les modules de l'autre
            for vieux in (f, f + ".sig"):
                if os.path.exists(vieux):
                    os.remove(vieux)
            continue
        subprocess.run(["bsdtar", "-xf", f, "-C", RACINE_PKG, "--exclude=.PKGINFO", "--exclude=.MTREE", "--exclude=.BUILDINFO", "--exclude=.INSTALL"],
                       check=False, capture_output=True)
    if not prêt():
        erreur("extraction incomplète")
    print(f"radv : prêt dans {CACHE}")


def _env_presentation():
    """Horloge de weston (MONOTONIC_RAW) en retard sur celle de Mesa (MONOTONIC) : écart qui grandit avec la durée d'allumage (57 s
    après 183 h). En FIFO, weston retient chaque image d'autant : écran noir pendant ce temps. MAILBOX n'attend pas (docs/banc.md)."""
    écart = time.clock_gettime(time.CLOCK_MONOTONIC) - time.clock_gettime(time.CLOCK_MONOTONIC_RAW)
    return {"MESA_VK_WSI_PRESENT_MODE": "mailbox"} if écart > 1 and "MESA_VK_WSI_PRESENT_MODE" not in os.environ else {}


def _env_weston():
    lib = os.path.join(RACINE_PKG, "usr/lib")
    dossiers = [d for d in glob.glob(os.path.join(lib, "libweston-*")) if os.path.isdir(d)]     # libweston-15, -17... selon la version
    dossiers.append(os.path.join(lib, "weston"))
    mods = [f for d in dossiers for f in glob.glob(os.path.join(d, "*.so"))]
    return {
        "LD_LIBRARY_PATH": ":".join([lib] + dossiers),
        "WESTON_MODULE_MAP": "".join(f"{os.path.basename(m)}={m};" for m in mods),
    }


def _env_pulse():
    p = os.path.join(RACINE_PKG, "usr/lib")
    return {"LD_LIBRARY_PATH": ":".join([p + "/pulseaudio/modules", p + "/pulseaudio", p])}


def _attend(cond, secs, quoi):
    t0 = time.time()
    while time.time() - t0 < secs:
        if cond():
            return
        time.sleep(0.2)
    erreur(f"{quoi} : délai dépassé")


def cpu_fils(pid, duree=6.0, n=6):
    """Fils les plus actifs de pid sur `duree` s (% d'un cœur) : [(nom, %)]."""
    hz = os.sysconf("SC_CLK_TCK")

    def lit():
        r = {}
        for t in os.listdir(f"/proc/{pid}/task"):
            try:
                st = open(f"/proc/{pid}/task/{t}/stat").read()
            except OSError:
                continue
            nom = st[st.index("(") + 1:st.rindex(")")]
            c = st[st.rindex(")") + 2:].split()
            r[t] = (nom, int(c[11]) + int(c[12]))
        return r

    a = lit()
    time.sleep(duree)
    b = lit()
    out = [(b[t][0], 100.0 * (b[t][1] - a[t][1]) / hz / duree) for t in b if t in a]
    return sorted(out, key=lambda x: -x[1])[:n]


def analyse_wav(chemin):
    w = wave.open(chemin)
    sr, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    a = array.array("h")
    a.frombytes(w.readframes(n))
    sec = sr * ch
    lignes, actifs = [], 0
    for s in range(len(a) // sec):
        seg = a[s * sec:(s + 1) * sec]
        pic = max(abs(x) for x in seg)
        if pic:
            actifs += 1
            if len(lignes) < 10:
                lignes.append(f"  t={s:3d} s : rms {math.sqrt(sum(x * x for x in seg) / len(seg)):7.1f}, crête {pic}")
    print(f"audio : {n / sr:.1f} s, {ch} canaux, {sr} Hz ; {actifs} s non silencieuses sur {len(a) // sec}")
    print("\n".join(lignes))


def _taille_ecran(env=()):
    """Arguments de weston : taille de l'écran simulé (XD_ECRAN=LxH, environnement ou --env ; défaut 1280x720)."""
    t = os.environ.get("XD_ECRAN") or "1280x720"
    for k, _, v in (kv.partition("=") for kv in env):
        if k == "XD_ECRAN":
            t = v
    largeur, _, hauteur = t.partition("x")
    if not (largeur.isdigit() and hauteur.isdigit()):
        erreur(f"XD_ECRAN={t} : attendu <largeur>x<hauteur>")
    return [f"--width={largeur}", f"--height={hauteur}"]


def lance(racine, dash_dir, donnees, secs, audio, env_sup, sortie_png, dossier):
    """Lance weston (+ pulse), dash ; mesure ; capture ; arrête ce qui a été lancé. Renvoie le dossier de sortie."""
    if not prêt():
        installe()
    os.makedirs(dossier, exist_ok=True)
    rt = tempfile.mkdtemp(prefix="xdradv-", dir="/run/user/%d" % os.getuid() if os.path.isdir("/run/user/%d" % os.getuid()) else None)
    os.chmod(rt, 0o700)
    lancés = []

    def démarre(argv, env, log, **kw):
        f = open(os.path.join(dossier, log), "wb")
        p = subprocess.Popen(argv, env=env, stdout=f, stderr=subprocess.STDOUT, start_new_session=True, **kw)
        lancés.append(p)
        return p

    base = dict(os.environ, XDG_RUNTIME_DIR=rt)
    try:
        socket = "wl-xdradv"
        w = RACINE_PKG
        démarre([os.path.join(w, "usr/bin/weston"), "--backend=headless", "--renderer=gl", f"--socket={socket}",
                 *_taille_ecran([f"{k}={v}" for k, v in env_sup.items()]), "--shell=kiosk-shell.so", "--debug"], dict(base, **_env_weston()), "weston.log")
        _attend(lambda: os.path.exists(os.path.join(rt, socket)), 20, "weston")
        env = dict(base, WAYLAND_DISPLAY=socket, SDL_VIDEODRIVER="wayland", VK_ICD_FILENAMES=ICD_RADV,
                   DASH_XAM_MODULE="2", DASH_PROFILE_MODE="xam", XENONDASH_ROOT=racine, DASH_FIRSTUSE="0", XKEYS_HOLD="0.12",
                   XENONDASH_LIBRARY_DIR=os.path.join(dossier, "bibliotheque"), DASH_AUDIO="nop",
                   LD_LIBRARY_PATH=os.path.join(racine, "out/runtime/stage/lib"), **_env_presentation(), **etat_xam(dossier))
        os.makedirs(env["XENONDASH_LIBRARY_DIR"], exist_ok=True)
        parec = None
        wav = os.path.join(dossier, "audio.wav")
        if audio:
            conf = os.path.join(rt, "pa.pa")
            open(conf, "w").write("load-module module-native-protocol-unix\nload-module module-null-sink sink_name=xdcap rate=48000 channels=2\nset-default-sink xdcap\n")
            pa = RACINE_PKG
            démarre([os.path.join(pa, "usr/bin/pulseaudio"), "-n", "--daemonize=no", "--exit-idle-time=-1", "--use-pid-file=no",
                     f"--dl-search-path={pa}/usr/lib/pulseaudio/modules", f"--file={conf}"], dict(base, **_env_pulse()), "pulseaudio.log")
            _attend(lambda: os.path.exists(os.path.join(rt, "pulse/native")), 20, "pulseaudio")
            if not shutil.which("parec"):
                erreur("parec absent (paquet libpulse)")
            parec = démarre(["parec", "-d", "xdcap.monitor", "--rate=48000", "--channels=2", "--format=s16le", "--file-format=wav", wav], base, "parec.log")
            env.update(DASH_AUDIO="real", SDL_AUDIODRIVER="pulseaudio")
        env.update(env_sup)
        log = os.path.join(dossier, "dash.log")
        dash = démarre([os.path.join(dash_dir, "dash"), f"--game_data_root={donnees}", f"--log_file={log}", "--log_flush_interval=1"], env, "out.log", cwd=donnees)
        print(f"radv : dash pid {dash.pid}, attente {secs} s")
        time.sleep(secs)
        if dash.poll() is not None:
            erreur(f"dash s'est arrêté (code {dash.returncode}) : voir {dossier}/out.log")
        rss = next((int(l.split()[1]) // 1024 for l in open(f"/proc/{dash.pid}/status") if l.startswith("VmRSS")), 0)
        fils = len(os.listdir(f"/proc/{dash.pid}/task"))
        print(f"mémoire : RSS {rss} Mo, {fils} fils")
        print("CPU (fils les plus actifs, % d'un cœur) : " + ", ".join(f"{n.strip()} {c:.0f} %" for n, c in cpu_fils(dash.pid)))
        shot = subprocess.run([os.path.join(w, "usr/bin/weston-screenshooter")], cwd=dossier, capture_output=True, text=True,
                              env=dict(base, WAYLAND_DISPLAY=socket, **_env_weston()), timeout=30)
        png = (sorted(glob.glob(os.path.join(dossier, "wayland-screenshot-*.png"))) or [None])[-1]
        if png:
            dest = sortie_png or os.path.join(dossier, "capture.png")
            shutil.move(png, dest)
            print(f"capture : {dest}")
        else:
            print("capture : échec " + (shot.stdout + shot.stderr).strip()[:200])
        if parec:
            parec.send_signal(signal.SIGINT)  # finalise l'en-tête WAV
            parec.wait(timeout=10)
            analyse_wav(wav)
            print(f"audio enregistré : {wav}")
    finally:
        for p in reversed(lancés):
            if p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
        for p in lancés:
            try:
                p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
        shutil.rmtree(rt, ignore_errors=True)
    return dossier


# --- mode session : weston + dash/jeu gardés vivants, pilotés par la manette virtuelle (tube DASH_TEST_PAD_FIFO) ---

def _etat(nom, dossier=None):
    d = dossier or os.path.join(os.environ.get("XD_BANC_RUNS", os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "work/banc")), nom)
    return d, os.path.join(d, "radv-session.json")


def _lit(nom):
    d, f = _etat(nom)
    if not os.path.exists(f):
        erreur(f"pas de session {nom} (radv.py sess start)")
    with open(f) as e:
        return d, json.load(e)


def _processus(variable):
    """[(instant de départ, pid)] des processus dont l'environnement contient « NOM=valeur », les plus anciens d'abord."""
    cle, trouvés = variable.encode(), []
    for p in os.listdir("/proc"):
        if not p.isdigit() or int(p) == os.getpid():
            continue
        try:
            with open(f"/proc/{p}/environ", "rb") as e:
                if cle not in e.read().split(b"\0"):
                    continue
            with open(f"/proc/{p}/stat") as e:
                trouvés.append((int(e.read().rsplit(")", 1)[1].split()[19]), int(p)))
        except OSError:
            pass
    return sorted(trouvés)


def _pid_jeu(st):
    """Processus (dash, puis jeu relancé) de la session : celui dont l'environnement porte le tube ; le plus récent."""
    trouvés = _processus(f"DASH_TEST_PAD_FIFO={st['fifo']}")
    return trouvés[-1][1] if trouvés else None


def _de_la_session(st):
    """Tous les processus de la session (weston, dash, superviseur, jeu), par leur dossier XDG_RUNTIME_DIR propre à elle : un PID
    retenu dans radv-session.json peut, après un redémarrage, appartenir à un autre programme."""
    return [p for _, p in _processus(f"XDG_RUNTIME_DIR={st['rt']}")]


def _vivant(pid):
    return bool(pid) and os.path.exists(f"/proc/{pid}")


def sess_start(a):
    if not prêt():
        installe()
    d, f = _etat(a.nom)
    if os.path.exists(f) and _de_la_session(_lit(a.nom)[1]):
        erreur(f"la session {a.nom} tourne encore (radv.py sess stop {a.nom})")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    rt = tempfile.mkdtemp(prefix="xdradv-", dir="/run/user/%d" % os.getuid() if os.path.isdir("/run/user/%d" % os.getuid()) else None)
    os.chmod(rt, 0o700)
    base = dict(os.environ, XDG_RUNTIME_DIR=rt)
    st = dict(rt=rt, socket="wl-xdradv", fifo=os.path.join(rt, "pad"), pids=[], log=os.path.join(d, "dash.log"),
              out=os.path.join(d, "out.log"), data=os.path.abspath(a.data), shots=0)
    try:
        _demarre_session(a, d, f, st, base)
    except BaseException:       # délai dépassé, Ctrl-C : ni weston ni dash ne restent derrière
        sess_stop(a, st)
        raise


def _demarre_session(a, d, f, st, base):
    racine = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    rt, socket, fifo, pids, log, data = (st[k] for k in ("rt", "socket", "fifo", "pids", "log", "data"))

    def démarre(argv, env, log, **kw):
        p = subprocess.Popen(argv, env=env, stdout=open(os.path.join(d, log), "wb"), stderr=subprocess.STDOUT, start_new_session=True, **kw)
        pids.append(p.pid)
        return p

    w = RACINE_PKG
    démarre([os.path.join(w, "usr/bin/weston"), "--backend=headless", "--renderer=gl", f"--socket={socket}", *_taille_ecran(a.env),
             "--shell=kiosk-shell.so", "--debug"], dict(base, **_env_weston()), "weston.log")
    _attend(lambda: os.path.exists(os.path.join(rt, socket)), 20, "weston")
    env = dict(base, WAYLAND_DISPLAY=socket, SDL_VIDEODRIVER="wayland", VK_ICD_FILENAMES=ICD_RADV, DASH_XAM_MODULE="2", DASH_PROFILE_MODE="xam",
               XENONDASH_ROOT=racine, DASH_FIRSTUSE="0", XKEYS_HOLD="0.12", DASH_AUDIO="nop", DASH_TEST_PAD_FIFO=fifo,
               SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS="1", XENONDASH_AUTOSCAN="1",
               XENONDASH_GAMES_DIR=os.path.expanduser(os.environ.get("XENONDASH_GAMES_DIR", "~/XenonDash/Games")),
               XENONDASH_LIBRARY_DIR=os.path.join(d, "bibliotheque"), LD_LIBRARY_PATH=os.path.join(racine, "out/runtime/stage/lib"),
               **_env_presentation(), **etat_xam(d))
    os.makedirs(env["XENONDASH_LIBRARY_DIR"], exist_ok=True)
    for kv in a.env:
        k, _, v = kv.partition("=")
        env[k] = v
    if a.jeu:                   # jeu recompilé seul (mode titre), sans passer par le Dashboard : session posée comme il la lègue
        jeu = os.path.abspath(a.jeu)
        if a.xuid and "DASH_XAM_STATE" in env:
            with open(os.path.join(env["DASH_XAM_STATE"], "session.txt"), "w") as s:
                s.write(f"xuid0={a.xuid.lower()}\n")
        argv, cwd = [jeu, f"--xam_data_root={data}"], os.path.dirname(jeu)
        if os.path.exists(os.path.join(cwd, "libruntime.so")):   # le runtime avec lequel le jeu a été compilé (ABI), pas celui du dépôt
            env["LD_LIBRARY_PATH"] = cwd + ":" + env["LD_LIBRARY_PATH"]
    else:
        build = os.path.abspath(a.build) if a.build else os.path.join(racine, "dashboards/2.0.13604.0/out/build/linux-amd64-relwithdebinfo")
        argv, cwd = [os.path.join(build, "dash"), f"--game_data_root={data}"], data
    dash = démarre(argv + [f"--log_file={log}", "--log_flush_interval=1"], env, "out.log", cwd=cwd)
    with open(f, "w") as e:
        json.dump(st, e)
    _attend(lambda: os.path.exists(fifo), 60, "tube de manette")
    time.sleep(0.5)
    sess_pad(argparse.Namespace(nom=a.nom, cmds=["attach"], pause=0.5))
    print(f"session {a.nom} : {'jeu' if a.jeu else 'dash'} pid {dash.pid}, tube {fifo}")


_tubes = {}         # chemin -> descripteur gardé ouvert


def _ouvre_tube(fifo, délai):
    fin = time.time() + délai
    while True:
        try:
            fd = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
            os.set_blocking(fd, True)
            return fd
        except OSError as e:
            if e.errno not in (errno.ENXIO, errno.ENOENT):
                raise
            if time.time() > fin:
                erreur(f"personne ne lit la manette virtuelle depuis {délai} s : dash ou le jeu est arrêté")
            time.sleep(0.2)


def _ecrit(fifo, lignes, délai=10):
    """Écrit dans le tube de la manette. Sans lecteur (dash ou jeu mort), une ouverture simple attendrait sans fin ; le jeu qui
    prend la suite du Dashboard met quelques secondes à recréer le tube (autre inode). Le tube reste ouvert d'une commande à l'autre :
    le lecteur ferme et rouvre le sien à chaque fin de fichier, et une écriture collée à la précédente tombait dans l'intervalle
    (EPIPE une fois sur deux)."""
    for l in lignes:
        for essai in range(3):
            fd = _tubes.get(fifo)
            try:
                if fd is not None and os.fstat(fd).st_ino != os.stat(fifo).st_ino:
                    raise BrokenPipeError
                if fd is None:
                    fd = _tubes[fifo] = _ouvre_tube(fifo, délai)
                os.write(fd, (l + "\n").encode())
                break
            except (BrokenPipeError, FileNotFoundError):
                if fd is not None:
                    os.close(_tubes.pop(fifo))
                if essai == 2:
                    raise


BOUTONS = ("a", "b", "x", "y", "back", "guide", "start", "ls", "rs", "lb", "rb", "up", "down", "left", "right")     # common/src/dash_test_pads.cpp
AXES = ("lx", "ly", "rx", "ry", "lt", "rt")


def mot_manette(c):
    """Commande de manette normalisée (boutons et axes en minuscules) ; ValueError si le tube l'ignorerait sans rien dire."""
    mot, *reste = c.split(":")
    if mot in ("raw", "wait"):
        if mot == "wait":
            float(reste[0] if len(reste) == 1 else "")
        return c
    mot = mot.lower()
    if mot == "axis":
        if len(reste) != 2 or reste[0].lower() not in AXES:
            raise ValueError(f"{c} : axis:<{'|'.join(AXES)}>:<-32768..32767>")
        return f"axis:{reste[0].lower()}:{int(reste[1])}"
    if mot not in BOUTONS + ("attach", "detach"):
        raise ValueError(f"{c} : commande inconnue ; boutons {' '.join(BOUTONS)}, attach, detach, wait:<s>, axis:<nom>:<valeur>, raw:<ligne>")
    if reste:
        float(reste[0])
    return ":".join([mot, *reste])


def sess_pad(a):
    """Commandes : attach, detach, <bouton> (appui 0,15 s), <bouton>:<s> (appui prolongé), wait:<s>, axis:<nom>:<valeur>, raw:<ligne>."""
    _, st = _lit(a.nom)
    try:
        a.cmds = [mot_manette(c) for c in a.cmds]       # tout vérifier avant d'envoyer quoi que ce soit
    except ValueError as e:
        erreur(f"manette : {e}")
    for c in a.cmds:
        if c == "attach":
            _ecrit(st["fifo"], ["attach 0"])
        elif c == "detach":
            _ecrit(st["fifo"], ["detach 0"])
        elif c.startswith("wait:"):
            time.sleep(float(c[5:]))
        elif c.startswith("raw:"):
            _ecrit(st["fifo"], [c[4:]])
        elif c.startswith("axis:"):
            _, nom, val = c.split(":")
            _ecrit(st["fifo"], [f"0 axis {nom} {val}"])
        else:
            bouton, _, duree = c.partition(":")
            _ecrit(st["fifo"], [f"0 {bouton} 1"])
            time.sleep(float(duree or 0.15))
            _ecrit(st["fifo"], [f"0 {bouton} 0"])
            time.sleep(a.pause)


def sess_shot(a):
    d, st = _lit(a.nom)
    w = RACINE_PKG
    subprocess.run([os.path.join(w, "usr/bin/weston-screenshooter")], cwd=d, capture_output=True, text=True,
                   env=dict(os.environ, XDG_RUNTIME_DIR=st["rt"], WAYLAND_DISPLAY=st["socket"], **_env_weston()), timeout=30)
    png = (sorted(glob.glob(os.path.join(d, "wayland-screenshot-*.png"))) or [None])[-1]
    if not png:
        erreur("capture : échec")
    dest = os.path.join(d, f"{a.label}.png")
    shutil.move(png, dest)
    print(f"capture : {dest}")


def sess_cpu(a):
    d, st = _lit(a.nom)
    pid = _pid_jeu(st)
    if not _vivant(pid):
        erreur("aucun processus dash/jeu vivant")
    rss = next((int(l.split()[1]) // 1024 for l in open(f"/proc/{pid}/status") if l.startswith("VmRSS")), 0)
    print(f"pid {pid} RSS {rss} Mo, {len(os.listdir(f'/proc/{pid}/task'))} fils")
    print("CPU (% d'un cœur) : " + ", ".join(f"{n.strip()} {c:.0f} %" for n, c in cpu_fils(pid, a.secs, 10)))


def sess_grep(a):
    d, st = _lit(a.nom)
    sys.exit(subprocess.run(["grep", "-a"] + a.args + [st["log"], st["out"]]).returncode)


def sess_stop(a, st=None):
    st = st or _lit(a.nom)[1]
    # Les plus anciens d'abord : le superviseur (sh) part avant le jeu qu'il surveille, sinon il relancerait le Dashboard.
    for sig, délai in ((signal.SIGTERM, 5), (signal.SIGKILL, 5)):
        fin = time.time() + délai
        while (tous := _de_la_session(st)) and time.time() < fin:
            for p in tous:
                try:
                    os.kill(p, sig)
                except ProcessLookupError:
                    pass
            time.sleep(0.5)
    if tous:
        erreur(f"processus encore vivants : {tous}")
    shutil.rmtree(st["rt"], ignore_errors=True)
    print(f"session {a.nom} arrêtée")


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "sess":
        ap = argparse.ArgumentParser(prog="radv.py sess")
        sp = ap.add_subparsers(dest="c", required=True)
        p = sp.add_parser("start")
        p.add_argument("nom")
        p.add_argument("--data", required=True)
        p.add_argument("--env", action="append", default=[])
        p.add_argument("--jeu", help="exécutable d'un jeu recompilé (bin/xdgame) lancé à la place du Dashboard ; --data = données de XAM")
        p.add_argument("--build", help="dossier de construction du Dashboard à lancer (défaut : celui de ce dépôt) : témoin d'une comparaison")
        p.add_argument("--xuid", help="avec --jeu : profil des données connecté au démarrage (hexadécimal)")
        p.set_defaults(f=sess_start)
        p = sp.add_parser("pad")
        p.add_argument("nom")
        p.add_argument("cmds", nargs="+")
        p.add_argument("--pause", type=float, default=0.5)
        p.set_defaults(f=sess_pad)
        p = sp.add_parser("shot")
        p.add_argument("nom")
        p.add_argument("label")
        p.set_defaults(f=sess_shot)
        p = sp.add_parser("cpu")
        p.add_argument("nom")
        p.add_argument("--secs", type=float, default=6.0)
        p.set_defaults(f=sess_cpu)
        p = sp.add_parser("grep")
        p.add_argument("nom")
        p.add_argument("args", nargs="+")
        p.set_defaults(f=sess_grep)
        p = sp.add_parser("stop")
        p.add_argument("nom")
        p.set_defaults(f=sess_stop)
        a = ap.parse_args(sys.argv[2:])
        a.f(a)
    elif len(sys.argv) > 1:
        sys.exit("usage : radv.py (installe weston et pulseaudio) | radv.py sess -h ; un essai simple : tools/xd radv")
    else:
        installe()
