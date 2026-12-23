#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Utilitaires du moteur de recettes (tools/recipe_build.py) : erreur, fichiers et hachages, progression, journaux, mémoire."""
import hashlib
import json
import os
import shutil
import subprocess
import threading
import time

STAGES = ["identify", "prepare", "extract", "scaffold", "codegen", "shaders", "compile"]

class RecipeError(Exception):
    def __init__(self, *a, details=None):
        super().__init__(*a)
        self.details = details or {}    # contexte d'echec : ecrit dans failure.json


# memoire reservee par tache de compilation : pic mesure 0,74 Go par clang (Trials Fusion, 13/12 ; 0,48 Go sur un fichier du Dashboard,
# 15/12), marge x1,35. 1,5 Go (x2) limitait le Deck a 5-6 taches pour 8 fils.
JOB_GB = 1.0


def data_home():
    return os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "xenondash")


def log(msg):
    print(f"[recipe] {msg}", flush=True)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_tree(paths):
    """Hachage de fichiers (chemins relatifs inclus) : revision d'un ensemble de sources."""
    h = hashlib.sha256()
    for base, rel in paths:
        p = os.path.join(base, rel)
        h.update(rel.encode() + b"\0")
        with open(p, "rb") as f:
            h.update(f.read())
    return h.hexdigest()


def write_if_changed(path, text):
    """Ecrit un fichier seulement si son contenu change : ninja/CMake relancent le codegen sur un simple changement de date."""
    if os.path.isfile(path) and open(path).read() == text:
        return
    with open(path, "w") as f:
        f.write(text)


def write_json(path, content):
    """Ecriture atomique : une coupure ne laisse pas un fichier tronque, relu en erreur a chaque construction suivante."""
    with open(path + ".tmp", "w") as f:
        json.dump(content, f, indent=1)
    os.replace(path + ".tmp", path)


def read_json(path):
    """Contenu d'un JSON ; None s'il est absent ou illisible."""
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def sync_tree(src, dst, skip=("__pycache__",)):
    """Copie src dans dst en ne touchant que les fichiers dont le contenu differe ; supprime ceux qui n'existent plus."""
    os.makedirs(dst, exist_ok=True)
    keep = set()
    for d, dirs, files in os.walk(src):
        dirs[:] = [x for x in dirs if x not in skip]
        rel = os.path.relpath(d, src)
        os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for f in files:
            a, b = os.path.join(d, f), os.path.normpath(os.path.join(dst, rel, f))
            keep.add(b)
            if not os.path.isfile(b) or open(a, "rb").read() != open(b, "rb").read():
                shutil.copy(a, b)
    for d, dirs, files in os.walk(dst):
        for f in files:
            if os.path.normpath(os.path.join(d, f)) not in keep:
                os.remove(os.path.join(d, f))


def tree_files(root, skip=("__pycache__", ".git")):
    out = []
    for d, dirs, files in os.walk(root):
        dirs[:] = sorted(x for x in dirs if x not in skip)
        for f in sorted(files):
            out.append((root, os.path.relpath(os.path.join(d, f), root)))
    return out


# --------------------------------------------------------------------------------------------------
# Progression
# --------------------------------------------------------------------------------------------------
class Progress:
    """progress.json : lu par le Dashboard (superposition de construction) ; ecrit de facon atomique."""

    def __init__(self, cache, estimate, weights=None):
        self.weights = weights or {}   # etape -> duree estimee (s) ; absente : poids egal
        self.lock = threading.Lock()
        self.tick_fn = None   # appelee chaque seconde par le battement de coeur (progression a l'estime d'une etape sans sortie)
        self.path = os.path.join(cache, "progress.json") if cache else None
        self.state = {"stage": "", "index": 0, "total": len(STAGES), "percent": 0.0, "message": "", "done": False,
                      "error": "", "pid": os.getpid(), "started": time.time(), "estimate_s": estimate, "stages": {}}

    def update(self, **kw):
        self.state.update(kw)
        self.state["elapsed_s"] = round(time.time() - self.state["started"], 1)
        if self.path:
            with self.lock:
                tmp = self.path + ".tmp"
                with open(tmp, "w") as f:
                    json.dump(self.state, f)
                os.replace(tmp, self.path)

    def start_heartbeat(self):
        """Ecrit progress.json chaque seconde (duree ecoulee a jour meme quand une etape ne dit rien)."""
        def beat():
            while not self.state.get("done") and not self.state.get("error"):
                if self.tick_fn:
                    try:
                        self.tick_fn()
                    except Exception:
                        pass
                else:
                    self.update()
                time.sleep(1)
        threading.Thread(target=beat, daemon=True).start()

    def _span(self, idx):
        """(debut, largeur) de l'etape idx en pourcentage, ponderes par la duree estimee de chaque etape."""
        w = [max(0.1, float(self.weights.get(n, 1.0))) for n in STAGES]
        tot = sum(w)
        return 100.0 * sum(w[:idx]) / tot, 100.0 * w[idx] / tot

    def stage(self, name, message=""):
        self.tick_fn = None
        if self.state["stage"] and self.state["stage"] != name:
            self.state["stages"][self.state["stage"]] = round(time.time() - self.state.get("stage_start", time.time()), 1)
        self.state["stage_start"] = time.time()
        idx = STAGES.index(name) if name in STAGES else 0
        self.update(stage=name, index=idx + 1, message=message, percent=round(self._span(idx)[0], 1))
        log(f"[{idx + 1}/{len(STAGES)}] {name} : {message}")

    def sub(self, fraction, message=None):
        """Avancement a l'interieur de l'etape courante (0..1)."""
        idx = self.state["index"] - 1
        start, width = self._span(max(idx, 0))
        pct = start + width * max(0.0, min(1.0, fraction))
        kw = {"percent": round(pct, 1)}
        if message is not None:
            kw["message"] = message
        self.update(**kw)


class Ahead:
    """Etape faite pendant une autre (les shaders pendant le codegen, qui n'occupe qu'un coeur) : priorite plus basse que l'etape
    affichee, progression montree seulement quand vient son tour. Pas un demon : si le codegen echoue, ce qui est commence se termine
    et servira au prochain essai."""

    def __init__(self, name, fn):
        self.name, self.error, self.seconds = name, None, 0.0
        self.prog = Progress(None, 0)      # sans fichier : seule l'etape affichee ecrit progress.json
        self.prog.state["index"] = STAGES.index(name) + 1
        self.fraction = 0.0
        self.prog.sub = self._sub
        self.thread = threading.Thread(target=self._run, args=(fn,), name=name)
        self.thread.start()

    def _sub(self, fraction, message=None):
        self.fraction = fraction
        if message is not None:
            self.prog.state["message"] = message

    def _run(self, fn):
        t0 = time.time()
        try:
            me = threading.get_native_id()     # ce fil et les commandes qu'il lance ; remonter une priorite deja plus basse est refuse
            if os.getpriority(os.PRIO_PROCESS, me) < 10:
                os.setpriority(os.PRIO_PROCESS, me, 10)
            fn(self.prog)
        except BaseException as e:
            self.error = e
        self.seconds = round(time.time() - t0, 1)

    def finish(self, prog):
        """Attend la fin en la montrant dans prog ; leve l'erreur de l'etape, sinon rend sa duree."""
        def tick():
            if self.prog.tick_fn:
                self.prog.tick_fn()
            prog.sub(self.fraction, self.prog.state["message"] or None)
        prog.tick_fn = tick
        self.thread.join()
        prog.tick_fn = None
        if self.error:
            raise self.error
        return self.seconds


def run_logged(cmd, log_path, cwd=None, env=None, on_line=None, check=True, timeout=None):
    """Execute une commande dont la sortie va dans log_path ; on_line(ligne) suit la progression."""
    e = dict(os.environ)
    if env:
        e.update(env)
    with open(log_path, "a") as lf:
        lf.write(f"\n$ {' '.join(map(str, cmd))}\n")
        lf.flush()
        p = subprocess.Popen(cmd, cwd=cwd, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             errors="replace", bufsize=1)
        t0 = time.time()
        for line in p.stdout:
            lf.write(line)
            if on_line:
                on_line(line)
            if timeout and time.time() - t0 > timeout:
                p.kill()
                break
        p.wait()
    if check and p.returncode != 0:
        tail = "".join(open(log_path, errors="replace").readlines()[-25:])
        raise RecipeError(f"commande en echec ({p.returncode}) : {' '.join(map(str, cmd))}\n{tail}")
    return p.returncode


def toml_value(v):
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, str):
        return "'" + v + "'"
    return str(v)


def free_gb(path):
    st = os.statvfs(path)
    return st.f_bavail * st.f_frsize / 1e9


def mem_gb():
    for line in open("/proc/meminfo"):
        if line.startswith("MemTotal"):
            return int(line.split()[1]) / 1e6
    return 0


def mem_available_gb():
    for line in open("/proc/meminfo"):
        if line.startswith("MemAvailable"):
            return int(line.split()[1]) / 1e6
    return 0
