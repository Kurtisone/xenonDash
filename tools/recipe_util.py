#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Utilitaires du moteur de recettes (tools/recipe_build.py) : erreur, fichiers et hachages, progression, journaux, mémoire."""
import collections
import glob
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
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


# Variables d'environnement qui portent des chemins de l'AppImage jusque sur la ligne de compilation (tools/appimage/AppRun)
BUILD_PATH_VARS = ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS", "PATH", "CMAKE_PREFIX_PATH", "CMAKE_ROOT", "PKG_CONFIG_LIBDIR",
                   "PKG_CONFIG_SYSROOT_DIR")


def stable_root(root):
    """AppImage : la racine est le lien <donnees>/runtime-<version>, et clang remonte au point de montage, different a chaque
    lancement. La compilation passe par le lien sans version <donnees>/build-root (memes chemins d'une version a l'autre : ccache
    retrouve ses objets). Hors AppImage : racine inchangee."""
    if not (os.path.basename(root).startswith("runtime-") and os.path.islink(root)):
        return root
    link = os.path.join(os.path.dirname(root), "build-root")
    real = os.path.realpath(root)
    if os.path.realpath(link) != real:
        tmp = f"{link}.{os.getpid()}"
        os.symlink(real, tmp)
        os.replace(tmp, link)
    for k in BUILD_PATH_VARS:
        if k in os.environ:
            os.environ[k] = os.environ[k].replace(root + "/", link + "/")
    # clang garde le chemin par lequel on l'appelle (en-tetes et lld cherches sous le lien). Dossier GCC donne sous usr/ : trouve par
    # le lien lib -> usr/lib du sysroot, les en-tetes C++ ont des « .. » que ninja reduit sans suivre le lien (tout serait perime)
    extra = " -no-canonical-prefixes"
    gcc = glob.glob(os.path.join(link, "toolchain", "sysroot", "usr", "lib", "gcc", "*", "*"))
    if gcc:
        extra += " --gcc-install-dir=" + max(gcc, key=lambda d: [int(n) for n in re.findall(r"\d+", os.path.basename(d))])
    for k in ("CFLAGS", "CXXFLAGS"):
        if k in os.environ:
            os.environ[k] += extra
    return link


def ccache_works():
    """ccache utilisable (celui de l'AppImage ou du systeme)."""
    if os.environ.get("XD_NO_CCACHE") or not shutil.which("ccache"):
        return False
    try:
        return subprocess.run(["ccache", "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30).returncode == 0
    except (OSError, subprocess.SubprocessError):
        return False


def compiler_version():
    return subprocess.run(["clang++", "--version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True).stdout.split("\n")[0]


def ccache_setup(base):
    """Reglages de ccache pour compiler un jeu dont le dossier de cache est `base` : les chemins sous ce dossier sont rendus relatifs,
    donc les objets d'une construction precedente (autre cle de cache) sont repris si le code est le meme."""
    os.environ.setdefault("CCACHE_DIR", os.path.join(data_home(), "ccache"))
    os.environ.setdefault("CCACHE_MAXSIZE", "2G")
    os.environ.update({
        "CCACHE_BASEDIR": base, "CCACHE_NOHASHDIR": "1",
        "CCACHE_SLOPPINESS": "pch_defines,time_macros,include_file_mtime,include_file_ctime",
        # la date et le dossier du clang de l'AppImage changent a chaque lancement : sa version seule
        "CCACHE_COMPILERCHECK": "string:" + compiler_version()})


def preprocess_command(command):
    """Commande qui construit un .pch (ligne de ninja) -> arguments qui ecrivent son contenu preprocesse, sans aucun numero de ligne ni
    chemin d'inclusion."""
    args = shlex.split(command)
    if os.path.basename(args[0]) == "ccache":
        args = args[1:]
    out, i = [], 0
    while i < len(args):
        a = args[i]
        if a in ("-o", "-MT", "-MF", "-x"):
            i += 2
        elif a == "-Xclang" and args[i + 1] == "-emit-pch":
            i += 2
        elif a in ("-c", "-MD"):
            i += 1
        else:
            out.append(a)
            i += 1
    return out[:-1] + ["-E", "-P", "-dD", "-x", "c++", out[-1]]     # le dernier argument est la source


def write_pch_sums(bdir, run):
    """Construit les en-tetes precompiles du projet, puis ecrit a cote de chacun la somme (.sum) de son contenu preprocesse. clang ne
    produit pas deux fois le meme .pch : ccache lit cette somme a la place (CCACHE_PCH_EXTSUM). Pas la liste des dependances de ninja :
    il reduit les « .. » sans suivre les liens du sysroot de l'AppImage (lib -> usr/lib). `run(cmd, env)` execute une commande de
    construction. Rend True si toutes les sommes sont ecrites."""
    targets = [os.path.relpath(os.path.join(dp, f), bdir) + ".pch" for dp, _, fs in os.walk(bdir) for f in fs if f == "cmake_pch.hxx"]
    if not targets:
        return False
    for t in targets:
        if os.path.exists(os.path.join(bdir, t + ".sum")):
            os.remove(os.path.join(bdir, t + ".sum"))
    # sans ccache : un .pch repris d'un autre dossier garderait les chemins de ce dossier
    run(["cmake", "--build", bdir, "--target", *targets], {"CCACHE_DISABLE": "1"})
    version = compiler_version()
    for t in targets:
        commands = subprocess.run(["ninja", "-C", bdir, "-t", "commands", t], stdout=subprocess.PIPE, text=True, check=True).stdout
        pre = subprocess.run(preprocess_command(commands.splitlines()[-1]), cwd=bdir, stdout=subprocess.PIPE)
        if pre.returncode != 0 or not pre.stdout:
            return False
        with open(os.path.join(bdir, t + ".sum"), "w") as f:
            f.write(hashlib.sha256(version.encode() + pre.stdout).hexdigest())
    return True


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


LOG_ERRORS = re.compile(r"(\berror\b|\berreur\b|FAILED|fatal|Traceback|undefined reference|undefined symbol|\w+Error\b|terminate called|Assertion)", re.I)
LOG_NOISE = re.compile(r"^\s*$|^\$ |^Recompiling shaders|^\[\d+/\d+\] (?!.*FAILED)|^\S*/(cc|c\+\+|clang\S*|g\+\+|gcc|ccache|cmake)\s|^: && |-Werror")


def log_excerpt(text, errors=12, tail=8, width=240):
    """Ce qu'il faut lire d'un journal en echec : premieres erreurs distinctes puis fin, sans progression ni lignes de compilateur.
    Les lignes d'une seule commande suffisent (run_logged les garde) : une erreur d'une construction precedente n'y figure pas."""
    lines = [l[:width] for l in re.split(r"[\r\n]+", text) if not LOG_NOISE.search(l)]
    err = list(dict.fromkeys(l for l in lines if LOG_ERRORS.search(l)))
    return err[:errors] + [l for l in lines[-tail:] if l not in err[:errors]], len(err)


def exit_meaning(code, text=""):
    """Phrase pour un code de sortie sans message : signal recu (negatif ou 128+n), compilateur tue (ninja le dit code=255)."""
    m = re.search(r"FAILED: \[code=(\d+)\]", text)
    if code > 0 and m:
        code = int(m.group(1))
    sig = -code if code < 0 else code - 128 if 128 < code < 160 else 0
    if sig:
        try:
            name = signal.Signals(sig).name
        except ValueError:
            name = f"signal {sig}"
        hint = {"SIGKILL": " (memoire insuffisante ?)", "SIGBUS": " (disque plein ou fichier tronque ?)"}.get(name, "")
        return f"processus arrete par {name}{hint}"
    if code == 255 and not re.search(r"\berror:", text):
        return "compilateur interrompu sans message d'erreur (tue : memoire insuffisante, arret de la session ?)"
    return ""


def compiler_killed(text):
    """Echec sans faute de source : aucun `error:` propre au code, le compilateur a ete tue. Refaisable avec moins de taches."""
    errs = [l for l in text.splitlines() if re.search(r"\berror:|undefined (?:reference|symbol)|No space left", l)]
    if not errs:   # aucun message : tue seulement si ninja donne le code d'un processus tue (255, 128+9, 128+15), sinon commande en echec muet
        return bool(re.search(r"FAILED: \[code=(?:255|137|143)\]", text))
    return "FAILED:" in text and all(re.search(r"unable to execute command|due to signal|cannot allocate|out of memory", l, re.I) for l in errs)


def failure_text(cmd, code, text):
    """Message d'un echec de commande : nom de l'outil, sens du code, erreurs du journal."""
    lines, _ = log_excerpt(text)
    why = exit_meaning(code, text)
    tool = next((os.path.basename(str(c)) for c in cmd if not str(c).startswith("-") and "python" not in os.path.basename(str(c))), str(cmd[0]))
    return "\n".join([f"{tool} en echec (code {code})" + (f" : {why}" if why else "")] + lines)


def build_error(cmd, code, text, log_path):
    return RecipeError(failure_text(cmd, code, text), details={"command": " ".join(map(str, cmd)), "exit_code": code,
                                                               "errors": log_excerpt(text)[0], "log": log_path})


def log_since(log_path, pos):
    with open(log_path, errors="replace") as f:
        f.seek(pos)
        return f.read()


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
        kept = collections.deque(maxlen=20000)      # sortie de cette commande seule (le journal garde aussi les precedentes)
        for line in p.stdout:
            lf.write(line)
            kept.append(line)
            if on_line:
                on_line(line)
            if timeout and time.time() - t0 > timeout:
                p.kill()
                break
        p.wait()
    if check and p.returncode != 0:
        raise build_error(cmd, p.returncode, "".join(kept), log_path)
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
