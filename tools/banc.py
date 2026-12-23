#!/usr/bin/env python3
"""Banc visuel du Dashboard 13604 sous Xvfb + lavapipe, piloté pas à pas.

Lance le Dashboard comme l'AppImage (rendu natif, XAM recompilé en mode 2, parcours profil XAM), sur un écran
Xvfb dédié, avec une COPIE du dossier de données et une COPIE de la bibliothèque de jeux (scan du démarrage) : les
profils, le journal et la bibliothèque de l'utilisateur ne sont pas touchés.
Chaque exécution a son dossier (captures, journaux, PID) ; les processus ne sont arrêtés que par leur PID.

Sous-commandes :
  start <nom> [--data D] [--build B] [--display N] [--env K=V ...] [--unset K ...] [--arg --x=y ...] [--boot S]
        [--library L] [--gdb [--gdb-pre P] [--gdb-x F]]
        démarre Xvfb puis dash, attend S secondes (60 par défaut), donne le focus à la fenêtre, capture <nom>_0.png ;
        la bibliothèque L (défaut ~/.local/share/xenondash/library) est copiée dans <dossier>/bibliotheque ; --unset
        retire une variable de l'environnement de dash (Dashboards sans XAM recompilé, 6770 ou 17559 : --unset
        DASH_XAM_MODULE --unset DASH_PROFILE_MODE, dont la seule présence active XAM recompilé ; le Dashboard Kinect,
        variante unique, les remet lui-même) ; --gdb lance dash sous gdb, qui écrit dans
        out.log la pile du fil fautif, l'instruction et les registres de la faute quand un signal échappe au runtime
        (plantage sans autre trace), puis les commandes gdb du fichier F ; P est lu avant le lancement (points
        d'arrêt ou de surveillance)
  keys  <nom> <touche>... [--pause S]   envoie les touches (tools/xkeys.py), attend S s (3), capture la suivante
  shot  <nom> [étiquette]               capture immédiate
  wait  <nom> <motif> [--timeout S]     attend (S s au plus, 120 par défaut) une ligne NOUVELLE du journal qui contient le motif
  cpu   <nom> [--secs S]                charge par fil sur S s (10), en % d'un cœur, fils les plus chargés d'abord
  grep  <nom> <motif>                   nombre de lignes du journal (dash.log + stdout) qui contiennent le motif
  stop  <nom>                           arrête dash puis Xvfb (par PID), indique si dash était encore vivant
  status <nom>
Code de sortie 1 : start, dash mort pendant le démarrage ; wait, motif absent ou dash arrêté.

Touches du Dashboard (common/src/dash_input.h) : A = Return ou space, B = Escape ou BackSpace, Start = p, Back = Tab,
LB/RB = 1/3, croix = flèches, Guide = g.
"""
import argparse
import errno
import json
import os
import re
import resource
import shutil
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BUILD = os.path.join(ROOT, "dashboards/2.0.13604.0/out/build/linux-amd64-relwithdebinfo")
DEFAULT_RUNS = os.environ.get("XD_BANC_RUNS", os.path.join(ROOT, "work/banc"))
LVP = "/usr/share/vulkan/icd.d/lvp_icd.json"


def copie_creuse(src, dst, *, follow_symlinks=True):
    """Copie d'un fichier (pour shutil.copytree) qui garde les trous. Les partitions système rejouées (`xdlib_*`, jusqu'à 7 Go)
    sont presque vides : copiées par shutil.copy2, elles occupent toute leur taille sur le disque."""
    if not follow_symlinks and os.path.islink(src):
        return shutil.copy2(src, dst, follow_symlinks=False)
    st = os.stat(src)
    if st.st_blocks * 512 >= st.st_size:
        return shutil.copy2(src, dst)
    # Lecture sans tampon : os.lseek déplace la position du fichier dans le dos d'un tampon, qui rendait alors les octets d'ailleurs.
    with open(src, "rb", buffering=0) as e, open(dst, "wb") as s:
        fin = 0
        while fin < st.st_size:
            try:
                debut = os.lseek(e.fileno(), fin, os.SEEK_DATA)
            except OSError as ex:
                if ex.errno != errno.ENXIO:     # ENXIO : plus de données jusqu'à la fin
                    raise
                break
            fin = os.lseek(e.fileno(), debut, os.SEEK_HOLE)
            e.seek(debut)
            s.seek(debut)
            reste = fin - debut
            while reste:
                bloc = e.read(min(reste, 1 << 20))
                if not bloc:
                    break
                s.write(bloc)
                reste -= len(bloc)
        s.truncate(st.st_size)
    shutil.copystat(src, dst)
    return dst


def run_dir(name):
    return os.path.join(DEFAULT_RUNS, name)


def load_state(name):
    p = os.path.join(run_dir(name), "state.json")
    if not os.path.exists(p):
        sys.exit(f"exécution inconnue : {name} ({p})")
    with open(p) as f:
        return json.load(f)


def save_state(name, st):
    with open(os.path.join(run_dir(name), "state.json"), "w") as f:
        json.dump(st, f, indent=1)


def alive(pid):
    try:
        os.kill(pid, 0)
    except OSError:
        return False
    try:  # zombie = mort
        with open(f"/proc/{pid}/stat") as f:
            return f.read().split(")")[-1].split()[0] != "Z"
    except OSError:
        return False


def ligne_commande(pid):
    """Ligne de commande d'un processus, arguments séparés par des espaces ; vide s'il n'existe plus."""
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            return f.read().replace(b"\0", b" ").decode("utf-8", "replace").strip()
    except OSError:
        return ""


def is_ours(pid, marker):
    """Vrai si le processus pid est bien celui qu'on a lancé (sa ligne de commande contient le marqueur)."""
    return marker in ligne_commande(pid)


def dash_en_cours():
    """PID des Dashboards qui tournent. Le shell « dash » du système ne compte pas."""
    r = subprocess.run(["pgrep", "-x", "-r", "R,S,D", "-u", str(os.getuid()), "dash"], capture_output=True, text=True)
    res = []
    for p in r.stdout.split():
        exe = os.path.realpath(f"/proc/{p}/exe")
        if os.path.basename(exe).startswith("dash") and not exe.startswith(("/usr/bin/", "/bin/")):
            res.append(int(p))
    return res


def capture(st, label=None):
    i = st.get("shots", 0)
    out = os.path.join(st["dir"], f"{st['name']}_{label if label else i}.png")
    fb = os.path.join(st["dir"], "fb", "Xvfb_screen0")
    r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools/xwd2png.py"), fb, out], capture_output=True, text=True)
    if r.returncode != 0:
        print(f"capture impossible : {r.stderr.strip()}")
        return None
    if not label:
        st["shots"] = i + 1
    print(f"capture : {out}")
    return out


def display_env(st):
    e = dict(os.environ)
    e["DISPLAY"] = f":{st['display']}"
    return e


def focus(st):
    e = display_env(st)
    r = subprocess.run(["xdotool", "search", "--onlyvisible", "."], capture_output=True, text=True, env=e, timeout=10)
    wins = r.stdout.split()
    if not wins:
        print("focus : aucune fenêtre visible")
        return False
    subprocess.run(["xdotool", "windowfocus", wins[-1]], env=e, timeout=10)
    return True


def log_lines(st):
    n = 0
    for p in (st["log"], st["out"]):
        try:
            with open(p, "rb") as f:
                n += sum(1 for _ in f)
        except OSError:
            pass
    return n


def user_library():
    """Bibliothèque de jeux de l'utilisateur, même règle que LibraryDir() de dash_launch.cpp."""
    if os.environ.get("XENONDASH_LIBRARY_DIR"):
        return os.environ["XENONDASH_LIBRARY_DIR"]
    return os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "xenondash", "library")


def etat_xam(d):
    """{DASH_XAM_STATE: <d>/xam} : état de XAM propre à l'exécution (session.txt, copies du firmware Kinect). Sans lui, un essai relancé
    par le Dashboard (langue, éditeur d'avatar, jeu) écrivait la session de la vraie installation, ou consommait la sienne. La clé locale
    y est copiée : elle signe les profils des données. Pas de clé à copier (jamais lancé ici) : {}, le Dashboard crée la sienne."""
    vrai = os.environ.get("DASH_XAM_STATE") or os.path.join(
        os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "xenondash", "xam")
    cle = os.path.join(vrai, "local_console.key")
    if not os.path.isfile(cle):
        return {}
    etat = os.path.join(os.path.abspath(d), "xam")
    os.makedirs(etat, exist_ok=True)
    shutil.copy2(cle, etat)
    return {"DASH_XAM_STATE": etat}


def cmd_start(a):
    d = run_dir(a.name)
    if os.path.exists(os.path.join(d, "state.json")):
        st = load_state(a.name)
        if alive(st.get("dash_pid", -1)) or alive(st.get("xvfb_pid", -1)):
            sys.exit(f"{a.name} tourne encore : banc.py stop {a.name}")
        shutil.rmtree(d)
    data = os.path.abspath(a.data)
    build = os.path.abspath(a.build)
    dash = os.path.join(build, getattr(a, "exe", None) or "dash")  # --exe avatar : éditeur d'avatar (dashboards/2.0.13604.0/avatar)
    appimage = getattr(a, "appimage", None)
    if appimage:  # --appimage : l'AppImage elle-même (AppRun : import, options et journal $DATA/dash.log) ; --data = son dossier de données
        dash = os.path.abspath(appimage)
    for p in (data, dash):
        if not os.path.exists(p):
            sys.exit(f"absent : {p}")
    if os.path.exists(f"/tmp/.X11-unix/X{a.display}") or os.path.exists(f"/tmp/.X{a.display}-lock"):
        sys.exit(f"l'écran :{a.display} est déjà pris (choisir --display)")
    os.makedirs(os.path.join(d, "fb"), exist_ok=True)   # après les contrôles : un refus ne laisse pas de dossier sans state.json
    xvfb = subprocess.Popen(["Xvfb", f":{a.display}", "-screen", "0", "1280x720x24", "-nocursor", "-fbdir", os.path.join(d, "fb"), "-nolisten", "tcp"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    for _ in range(50):
        if os.path.exists(os.path.join(d, "fb", "Xvfb_screen0")):
            break
        time.sleep(0.1)
    else:
        xvfb.kill()
        sys.exit(f"Xvfb n'a pas ouvert l'écran :{a.display}")
    env = dict(os.environ)
    env.update({
        "DISPLAY": f":{a.display}",
        "VK_ICD_FILENAMES": LVP,
        "DASH_AUDIO": "nop",
        "LD_LIBRARY_PATH": os.path.join(ROOT, "out/runtime/stage/lib"),   # runtime du dépôt (tools/runtime.py) ; dash a aussi sa copie voisine
        # Comme tools/appimage/AppRun (variante XAM) :
        "DASH_XAM_MODULE": "2",
        "DASH_PROFILE_MODE": "xam",
        "XENONDASH_ROOT": ROOT,
        "XENONDASH_AUTOSCAN": "1",
        "XENONDASH_GAMES_DIR": os.path.expanduser(os.environ.get("XENONDASH_GAMES_DIR", "~/XenonDash/Games")),
        "XKEYS_HOLD": "0.12",
        # Console déjà configurée : sans cela, les instantanés de données ouvrent la première mise en route (--env DASH_FIRSTUSE=1).
        "DASH_FIRSTUSE": "0",
    })
    # Bibliothèque de jeux : le scan du démarrage (XENONDASH_AUTOSCAN) écrit games.auto.toml, library.json et icons/
    # dans XENONDASH_LIBRARY_DIR, sinon dans celle de l'utilisateur (~/.local/share/xenondash/library), qu'une exécution
    # avec un autre dossier de jeux réécrivait. Copie propre à l'exécution, amorcée depuis --library (par défaut la
    # bibliothèque de l'utilisateur, lue seulement) pour que le scan reste incrémental (cache par chemin).
    lib = os.path.join(d, "bibliotheque")
    seed = os.path.abspath(getattr(a, "library", None) or user_library())
    if os.path.isdir(seed):
        shutil.copytree(seed, lib, symlinks=True)
    env["XENONDASH_LIBRARY_DIR"] = lib
    if not any(kv.startswith("XDG_DATA_HOME=") for kv in a.env or []):  # --appimage dans un dossier à part : son état y est déjà
        env.update(etat_xam(d))
    for kv in a.env or []:
        k, _, v = kv.partition("=")
        env[k] = v
    # Options absentes de l'espace de noms que construit tools/banc_suite.py : getattr.
    for k in getattr(a, "unset", None) or []:
        env.pop(k, None)
    log = os.path.join(d, "dash.log")
    out = os.path.join(d, "out.log")
    argv = [dash, f"--game_data_root={data}", f"--log_file={log}", "--log_flush_interval=1"] + (a.arg or [])
    if appimage:
        log = os.path.join(data, "dash.log")
        argv = [dash] + (a.arg or [])
        env["APPIMAGE_EXTRACT_AND_RUN"] = "1"
        for k in ("LD_LIBRARY_PATH", "DASH_XAM_MODULE", "DASH_PROFILE_MODE", "XENONDASH_ROOT"):
            env.pop(k, None)
    gdb_x, gdb_pre = getattr(a, "gdb_x", None), getattr(a, "gdb_pre", None)
    if getattr(a, "gdb", False) or gdb_x or gdb_pre:
        # Plantage sans trace (le noyau n'en garde pas de core) : gdb laisse passer au gestionnaire d'exceptions du runtime
        # les signaux qu'il traite (accès MMIO, surveillance d'écriture du GPU) et s'arrête sur raise(), qu'appelle
        # DispatchUnhandledSignal (core/exception_handler_posix.cpp) pour un signal qu'il ne traite pas, après avoir
        # rétabli le traitement par défaut. La pile du fil fautif va dans out.log, puis le cadre 3 (raise, gestionnaire
        # du runtime, cadre du signal, puis la fonction fautive) : instruction et registres au moment de la faute ; ensuite
        # les commandes du fichier --gdb-x, s'il y en a un, et gdb termine dash. Le fichier --gdb-pre est lu avant le
        # lancement (points d'arrêt ou de surveillance, en Python au besoin).
        extra = ["-x", os.path.abspath(gdb_x)] if gdb_x else []
        pre = ["-x", os.path.abspath(gdb_pre)] if gdb_pre else []
        argv = ["gdb", "-q", "-batch", "-iex", "set debuginfod enabled off", "-ex", "set pagination off",
                "-ex", "set print thread-events off", "-ex", "set breakpoint pending on",
                "-ex", "handle SIGSEGV SIGBUS SIGILL SIGPIPE SIGUSR1 SIGUSR2 nostop noprint pass",
                "-ex", "break raise"] + pre + ["-ex", "run", "-ex", "bt 60", "-ex", "frame 3", "-ex", "x/2i $pc",
                "-ex", "info registers"] + extra + ["-ex", "kill", "--args"] + argv

    def child_setup():
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

    with open(out, "wb") as fo:
        p = subprocess.Popen(argv, cwd=data, env=env, stdout=fo, stderr=subprocess.STDOUT, preexec_fn=child_setup, start_new_session=True)
    st = {"name": a.name, "dir": d, "display": a.display, "dash_pid": p.pid, "xvfb_pid": xvfb.pid, "log": log, "out": out,
          "data": data, "build": build, "marker": os.path.basename(dash) if appimage else log, "appimage": bool(appimage), "env": a.env or [], "args": a.arg or [], "t0": time.time(), "shots": 0}
    save_state(a.name, st)
    print(f"dash pid {p.pid}, Xvfb pid {xvfb.pid}, écran :{a.display}, journal {log}")
    t_end = time.time() + a.boot
    while time.time() < t_end:
        if not alive(p.pid):
            print(f"dash a quitté pendant le démarrage (code {p.poll()})")
            break
        time.sleep(1)
    vivant = alive(p.pid)
    if vivant:
        focus(st)
        time.sleep(3)
    capture(st)
    save_state(a.name, st)
    return 0 if vivant else 1


def cmd_keys(a):
    st = load_state(a.name)
    if not alive(st["dash_pid"]):
        print("attention : dash ne tourne plus")
    env = display_env(st)  # xkeys.py donne lui-même le focus à la fenêtre du haut
    env["XKEYS_HOLD"] = env.get("XKEYS_HOLD", "0.12")
    r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools/xkeys.py")] + a.keys, env=env, timeout=120)
    time.sleep(a.pause)
    capture(st)
    save_state(a.name, st)
    return r.returncode


def cmd_shot(a):
    st = load_state(a.name)
    capture(st, a.label)
    save_state(a.name, st)


def cmd_wait(a):
    st = load_state(a.name)
    rx = re.compile(a.pattern)
    seen = {}
    for p in (st["log"], st["out"]):
        try:
            seen[p] = os.path.getsize(p)
        except OSError:
            seen[p] = 0
    t_end = time.time() + a.timeout
    while time.time() < t_end:
        for p in (st["log"], st["out"]):
            try:
                with open(p, "rb") as f:
                    f.seek(seen[p])
                    chunk = f.read()
                    seen[p] += len(chunk)
            except OSError:
                continue
            for line in chunk.decode("utf-8", "replace").splitlines():
                if rx.search(line):
                    print(f"trouvé après {a.timeout - (t_end - time.time()):.0f} s : {line[:200]}")
                    return 0
        if not alive(st["dash_pid"]):
            print("dash a quitté")
            return 1
        time.sleep(1)
    print(f"motif absent après {a.timeout} s")
    return 1


def thread_ticks(pid):
    res = {}
    for tid in os.listdir(f"/proc/{pid}/task"):
        try:
            with open(f"/proc/{pid}/task/{tid}/stat") as f:
                s = f.read()
            comm = s[s.index("(") + 1:s.rindex(")")]
            fields = s[s.rindex(")") + 2:].split()
            res[tid] = (comm, int(fields[11]) + int(fields[12]))  # utime + stime
        except (OSError, ValueError):
            pass
    return res


def cmd_cpu(a):
    st = load_state(a.name)
    pid = st["dash_pid"]
    if not alive(pid):
        sys.exit("dash ne tourne plus")
    hz = os.sysconf("SC_CLK_TCK")
    t0 = thread_ticks(pid)
    time.sleep(a.secs)
    t1 = thread_ticks(pid)
    rows = []
    for tid, (comm, ticks) in t1.items():
        d = ticks - t0.get(tid, (comm, ticks))[1]
        rows.append((100.0 * d / hz / a.secs, tid, comm))
    rows.sort(reverse=True)
    total = sum(r[0] for r in rows)
    print(f"charge totale {total:.0f} % d'un cœur sur {a.secs} s ({len(rows)} fils) ; les plus chargés :")
    for pct, tid, comm in rows[:a.top]:
        print(f"  {pct:6.1f} %  {tid:>8}  {comm}")


def cmd_grep(a):
    st = load_state(a.name)
    n = 0
    rx = re.compile(a.pattern)
    for p in (st["log"], st["out"]):
        try:
            with open(p, "rb") as f:
                for line in f:
                    if rx.search(line.decode("utf-8", "replace")):
                        n += 1
                        if n <= a.show:
                            print(line.decode("utf-8", "replace").rstrip()[:220])
        except OSError:
            pass
    print(f"{n} ligne(s) pour « {a.pattern} »")


def stop_pid(pid, marker, sig=signal.SIGKILL):
    if alive(pid) and is_ours(pid, marker):
        os.kill(pid, sig)
        for _ in range(50):
            if not alive(pid):
                return True
            time.sleep(0.1)
    return not alive(pid)


def relaunched_pids(st):
    """Processus nés du dash de cette exécution après un changement de titre (superviseur de common/src/dash_launch.cpp : Dashboard ->
    éditeur d'avatar -> Dashboard, PID différents, nouvelle session) : ceux dont l'environnement contient DISPLAY=:<écran> ET le dossier
    de journal de l'exécution dans la ligne de commande (--log_file=<dossier>/dash.log[.avatar])."""
    out = []
    me = os.getpid()
    for e in os.listdir("/proc"):
        if not e.isdigit() or int(e) in (me, st["dash_pid"], st["xvfb_pid"]):
            continue
        cmd = ligne_commande(e)
        try:
            with open(f"/proc/{e}/environ", "rb") as f:
                env = f.read().decode("utf-8", "replace")
        except OSError:
            continue
        if f"DISPLAY=:{st['display']}\0" in env + "\0" and (st["dir"] in cmd or st.get("appimage")) and "Xvfb" not in cmd:
            out.append(int(e))
    return out


def cmd_stop(a):
    st = load_state(a.name)
    was = alive(st["dash_pid"])
    stop_pid(st["dash_pid"], st.get("marker", st["log"]))
    # Dashboard relancé par le superviseur après un titre natif : d'abord le shell superviseur (sinon il relancerait le Dashboard),
    # puis les processus restants.
    kids = relaunched_pids(st)
    for pid in sorted(kids, key=lambda p: "sh -c" not in ligne_commande(p)):
        try:
            os.kill(pid, signal.SIGKILL)
            was = True
        except OSError:
            pass
    stop_pid(st["xvfb_pid"], f":{st['display']}", signal.SIGTERM)
    print(f"dash {'vivant' if was else 'déjà arrêté'} au moment de l'arrêt ; {log_lines(st)} lignes de journal ; dossier {st['dir']}")


def cmd_status(a):
    st = load_state(a.name)
    print(f"dash {st['dash_pid']} {'vivant' if alive(st['dash_pid']) else 'arrêté'} ; Xvfb {st['xvfb_pid']} "
          f"{'vivant' if alive(st['xvfb_pid']) else 'arrêté'} ; {time.time() - st['t0']:.0f} s ; {st.get('shots', 0)} captures")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("start")
    p.add_argument("name")
    p.add_argument("--data", required=True)
    p.add_argument("--build", default=DEFAULT_BUILD)
    p.add_argument("--appimage", help="chemin d'une AppImage à lancer à la place de dash (--data : son dossier de données, ex. <XDG>/xenondash/<version> ; XDG_DATA_HOME via --env)")
    p.add_argument("--exe", default="dash", help="exécutable du dossier de build (dash ; avatar : éditeur d'avatar ; biometric : Kinect ID)")
    p.add_argument("--display", type=int, default=96)
    p.add_argument("--env", action="append")
    p.add_argument("--unset", action="append")
    p.add_argument("--arg", action="append")
    p.add_argument("--boot", type=int, default=60)
    p.add_argument("--library", help="bibliothèque copiée pour l'exécution (défaut : celle de l'utilisateur)")
    p.add_argument("--gdb", action="store_true", help="dash sous gdb : pile du fil fautif dans out.log en cas de plantage")
    p.add_argument("--gdb-x", help="avec --gdb : fichier de commandes gdb exécutées après la pile, au cadre fautif")
    p.add_argument("--gdb-pre", help="avec --gdb : fichier de commandes gdb lues avant le lancement (points d'arrêt)")
    p.set_defaults(fn=cmd_start)
    p = sp.add_parser("keys")
    p.add_argument("name")
    p.add_argument("keys", nargs="+")
    p.add_argument("--pause", type=float, default=3.0)
    p.set_defaults(fn=cmd_keys)
    p = sp.add_parser("shot")
    p.add_argument("name")
    p.add_argument("label", nargs="?")
    p.set_defaults(fn=cmd_shot)
    p = sp.add_parser("wait")
    p.add_argument("name")
    p.add_argument("pattern")
    p.add_argument("--timeout", type=int, default=120)
    p.set_defaults(fn=cmd_wait)
    p = sp.add_parser("cpu")
    p.add_argument("name")
    p.add_argument("--secs", type=float, default=10.0)
    p.add_argument("--top", type=int, default=8)
    p.set_defaults(fn=cmd_cpu)
    p = sp.add_parser("grep")
    p.add_argument("name")
    p.add_argument("pattern")
    p.add_argument("--show", type=int, default=5)
    p.set_defaults(fn=cmd_grep)
    p = sp.add_parser("stop")
    p.add_argument("name")
    p.set_defaults(fn=cmd_stop)
    p = sp.add_parser("status")
    p.add_argument("name")
    p.set_defaults(fn=cmd_status)
    a = ap.parse_args()
    sys.exit(a.fn(a) or 0)


if __name__ == "__main__":
    main()
