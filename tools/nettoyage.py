# SPDX-License-Identifier: GPL-3.0-or-later
"""Ce que `tools/xd sync` et `clean` peuvent effacer sans gêner une autre session : qui se sert d'un dossier, worktrees finis,
temporaires des outils, vieux journaux. Rien n'est supprimé ici sauf par `efface`."""
import collections
import os
import re
import shutil
import signal
import subprocess
import tempfile
import time

AGE_TEMPORAIRE = 2 * 3600       # sans écriture depuis ce délai : reste d'un outil tué, pas un essai en cours
AGE_JOURNAL = 24 * 3600
AGE_NEUF = 24 * 3600
REGENERABLE = ("banc", "appimage", "appimage-tools")    # sous work/ d'un worktree ; le reste peut être à l'utilisateur

# noms donnés par les outils du dépôt (mkdtemp, tests catch2). Les anonymes de Python (tmpXXXX, pymp-) ne sont pas attribuables ;
# xenondash-content-<uid> appartient au Dashboard lancé
TEMPORAIRES = re.compile(r"xd-|xdtest|xdradv|xenondash-(?!content)|d3dmatch-|dashmiss-|hudsh-|xcont-|rt_achievement_"
                         r"|runtime_(\w+_test(_|$)|vfs_overwrite_)"
                         r"|test_(config|save_config|deferred_cvar|precedence|late_precedence)\.toml$")

Processus = collections.namedtuple("Processus", "ppid pgid sid nom chemins commande")


def _lien(p):
    try:
        return os.readlink(p).removesuffix(" (deleted)")
    except OSError:
        return ""


def processus():
    """pid -> Processus de cet utilisateur : dossier courant, exécutable, fichiers ouverts, ligne de commande."""
    res = {}
    for pid in filter(str.isdigit, os.listdir("/proc")):
        d = f"/proc/{pid}"
        try:
            if os.stat(d).st_uid != os.getuid():
                continue
            with open(f"{d}/stat", encoding="utf-8", errors="replace") as f:
                nom, champs = f.read().split("(", 1)[1].rsplit(")", 1)
            with open(f"{d}/cmdline", encoding="utf-8", errors="replace") as f:
                commande = f.read().replace("\0", "\n")
        except OSError:         # terminé entre-temps
            continue
        try:
            ouverts = [_lien(f"{d}/fd/{x}") for x in os.listdir(f"{d}/fd")]
        except OSError:
            ouverts = []
        ppid, pgid, sid = map(int, champs.split()[1:4])
        res[int(pid)] = Processus(ppid, pgid, sid, nom, {_lien(f"{d}/cwd"), _lien(f"{d}/exe"), *ouverts} - {""}, commande)
    return res


def lignee(procs, pid):
    """Ce processus, ses ancêtres, et le reste de sa ligne de commande (`xd sync | tail`). Un travail en arrière-plan de la même
    session n'en fait pas partie : autre groupe."""
    anc, session = set(), procs[pid].sid
    while pid in procs and pid not in anc:
        anc.add(pid)
        pid = procs[pid].ppid
    groupes = {procs[p].pgid for p in anc if procs[p].sid == session}
    return anc | {p for p, x in procs.items() if x.pgid in groupes}


def utilisateurs(chemin, procs, sauf=()):
    """pid des processus qui se servent de ce fichier ou dossier (courant, exécutable, ouvert, ou nommé dans la commande)."""
    nomme = re.compile(re.escape(chemin) + r"(?![\w.-])")
    return sorted(p for p, x in procs.items() if p not in sauf and
                  (any(c == chemin or c.startswith(chemin + "/") for c in x.chemins) or nomme.search(x.commande)))


def arrete(pids, delai=3):
    """Fin demandée, puis forcée. Rend les pid encore là."""
    for sig in (signal.SIGTERM, signal.SIGKILL):
        for p in pids:
            try:
                os.kill(p, sig)
            except ProcessLookupError:
                pass
        fin = time.time() + delai
        while pids and time.time() < fin:
            pids = [p for p in pids if vivant(p)]
            time.sleep(0.05)
        if not pids:
            break
    return pids


def vivant(pid):
    try:
        with open(f"/proc/{pid}/stat", encoding="utf-8", errors="replace") as f:
            return f.read().rsplit(")", 1)[1].split()[0] not in "ZX"
    except OSError:
        return False


def _git(dossier, *a):
    """(code, sortie) de git dans ce dossier."""
    r = subprocess.run(["git", "-C", dossier, *a], capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def worktrees(depot):
    """[(chemin, branche ou "", tête, verrouillé)] ; le premier est la copie principale."""
    res = []
    for bloc in _git(depot, "worktree", "list", "--porcelain")[1].split("\n\n"):
        d = dict(l.split(" ", 1) if " " in l else (l, "") for l in bloc.splitlines())
        if "worktree" in d:
            res.append((d["worktree"], d.get("branch", "").removeprefix("refs/heads/"), d.get("HEAD", ""), "locked" in d))
    return res


def integree(depot, ref, cible="origin/main"):
    """Vrai si `cible` contient déjà tout `ref` : ancêtre, ou mêmes modifications commit par commit (poussé puis rebasé)."""
    if _git(depot, "merge-base", "--is-ancestor", ref, cible)[0] == 0:
        return True
    rc, fusions = _git(depot, "rev-list", "--merges", f"{cible}..{ref}")
    if rc or fusions:           # `git cherry` ignore les fusions : leur contenu propre serait perdu
        return False
    rc, l = _git(depot, "cherry", cible, ref)
    return rc == 0 and bool(l) and all(x.startswith("-") for x in l.splitlines())


def travail_en_cours(chem):
    """Vrai si ce worktree a des fichiers modifiés ou nouveaux, ou si git ne peut pas le dire (dossier déjà effacé : faux)."""
    if not os.path.isdir(chem):
        return False
    rc, l = _git(chem, "status", "--porcelain")
    return bool(rc or l)


def donnees_propres(chem):
    """Contenus de work/ et firmware/ (ignorés par git) qu'aucune commande ne refait."""
    res = []
    for d, connus in (("work", REGENERABLE), ("firmware", ())):
        p = os.path.join(chem, d)
        if os.path.isdir(p) and not os.path.islink(p):
            res += [f"{d}/{x}" for x in sorted(os.listdir(p)) if x not in connus and not x.startswith("xdradvai-")
                    and not os.path.islink(os.path.join(p, x))]
    return res


def neuf(chem):
    """Vrai pour un worktree créé depuis moins d'un jour où rien n'a été commité : une session commence, elle n'a pas fini."""
    l = [x.split() for x in _git(chem, "reflog", "show", "--format=%H %gd", "--date=unix", "HEAD")[1].splitlines()]
    if not l or len({x[0] for x in l}) > 1:
        return False
    return time.time() - int(re.search(r"\{(\d+)", l[-1][1]).group(1)) < AGE_NEUF


def _dernier_changement(p):
    t = os.lstat(p).st_mtime
    for dp, dn, fn in os.walk(p):
        for x in dn + fn:
            try:
                t = max(t, os.lstat(os.path.join(dp, x)).st_mtime)
            except OSError:
                pass
    return t


def temporaires(procs, dossiers=None, age=AGE_TEMPORAIRE):
    """Restes des outils du dépôt dans /tmp et /run/user : à nous, sans écriture depuis `age`, dont aucun processus ne se sert ;
    et verrous d'affichages Xvfb dont le serveur est mort."""
    res = []
    if not dossiers:            # XD_TMP : dossiers des tests
        dossiers = os.environ["XD_TMP"].split(":") if "XD_TMP" in os.environ else (tempfile.gettempdir(), "/tmp", f"/run/user/{os.getuid()}")
    for d in dict.fromkeys(dossiers):
        for x in sorted(os.listdir(d)) if os.path.isdir(d) else ():
            p = os.path.join(d, x)
            try:
                if os.lstat(p).st_uid != os.getuid():
                    continue
                if m := re.fullmatch(r"\.X(\d+)-lock", x):
                    with open(p) as f:
                        serveur = int(f.read())
                    if not os.path.exists(f"/proc/{serveur}"):
                        res += [p] + [s for s in (os.path.join(d, ".X11-unix", "X" + m[1]),) if os.path.exists(s)]
                elif (TEMPORAIRES.match(x) or _appimagetool(p)) and time.time() - _dernier_changement(p) > age \
                        and not utilisateurs(p, procs):
                    res.append(p)
            except (OSError, ValueError):
                pass
    return res


def _appimagetool(p):
    """appimagetool déballé par make_appimage.sh (les autres AppImage de l'utilisateur ne nous regardent pas)."""
    return os.path.basename(p).startswith("appimage_extracted_") and os.path.exists(os.path.join(p, "appimagetool.desktop"))


def vieux_journaux(depot, age=AGE_JOURNAL):
    d = os.path.join(depot, "out", "xd")
    return [os.path.join(d, x) for x in sorted(os.listdir(d)) if x.endswith(".log")
            and time.time() - os.lstat(os.path.join(d, x)).st_mtime > age] if os.path.isdir(d) else []


def caches_python(depot):
    return [os.path.join(dp, "__pycache__") for dp, dn, _ in os.walk(os.path.join(depot, "tools")) if "__pycache__" in dn]


def orphelins(depot):
    """(vides, pleins) : dossiers de .claude/worktrees que git ne connaît plus."""
    d = os.path.join(depot, ".claude", "worktrees")
    connus = {os.path.realpath(w[0]) for w in worktrees(depot)}
    res = [], []
    for x in sorted(os.listdir(d)) if os.path.isdir(d) else ():
        p = os.path.join(d, x)
        if os.path.realpath(p) not in connus:
            res[not (os.path.isdir(p) and not os.listdir(p))].append(p)
    return res


def efface(p):
    if os.path.isdir(p) and not os.path.islink(p):
        shutil.rmtree(p, ignore_errors=True)
    else:
        try:
            os.remove(p)
        except OSError:
            pass
    return not os.path.lexists(p)
