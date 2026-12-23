# SPDX-License-Identifier: GPL-3.0-or-later
"""À quelle copie de travail appartient un processus de test (Dashboard, Xvfb, jeu recompilé, weston) ?

Plusieurs sessions travaillent en même temps, chacune dans son worktree : une commande lancée ici ne doit ni arrêter le
Dashboard d'une autre, ni effacer les fichiers temporaires qu'il utilise. Seule la lecture de /proc sert, aucun nom deviné.
"""
import os
import re
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORKTREES = os.path.join(".claude", "worktrees")


def principale(racine=ROOT):
    """Copie principale d'où vient `racine` (un worktree est sous <principale>/.claude/worktrees/<nom>)."""
    return racine.split(os.sep + WORKTREES + os.sep)[0]


def _lu(chemin):
    try:
        with open(chemin, "rb") as f:
            return f.read().replace(b"\0", b"\n").decode("utf-8", "replace")
    except OSError:
        return ""


def _lien(chemin):
    try:
        return os.readlink(chemin)
    except OSError:
        return ""


def traces(pid, proc="/proc"):
    """Ce qui rattache un processus à une copie, du plus sûr au moins sûr : exécutable, arguments, dossier courant, environnement."""
    d = os.path.join(proc, str(pid))
    return [_lien(os.path.join(d, "exe")), _lu(os.path.join(d, "cmdline")), _lien(os.path.join(d, "cwd")), _lu(os.path.join(d, "environ"))]


def copie_de(pid, proc="/proc", racine=ROOT):
    """Racine de la copie de travail du processus ; None si rien ne la dit (AppImage de l'utilisateur, par exemple).
    Un worktree nommé par une trace moins sûre l'emporte sur la copie principale : toutes les données de référence y sont."""
    base = principale(racine)
    lu = traces(pid, proc)
    for t in lu:
        m = re.search(re.escape(os.path.join(base, WORKTREES) + os.sep) + r"([^/\s]+)", t)
        if m:
            return os.path.join(base, WORKTREES, m.group(1))
    return base if any(re.search(re.escape(base) + r"(/|\s|$)", t) for t in lu) else None


def nom_copie(copie):
    if copie is None:
        return "origine inconnue"
    return f"worktree {os.path.basename(copie)}" if os.sep + WORKTREES + os.sep in copie else "copie principale"


def partage(pids, proc="/proc", racine=ROOT):
    """(PID de cette copie, [(PID, à qui)] des autres)."""
    miens, autres = [], []
    for p in pids:
        c = copie_de(p, proc, racine)
        if c == racine:
            miens.append(p)
        else:
            autres.append((p, nom_copie(c)))
    return miens, autres


def en_usage(chemins, proc="/proc"):
    """Parmi `chemins`, ceux qu'un processus vivant de l'utilisateur nomme (arguments, environnement, dossier courant)."""
    restants, pris = set(chemins), set()
    for p in os.listdir(proc):
        if not p.isdigit() or int(p) == os.getpid() or not restants:
            continue
        t = "\n".join(traces(p, proc))
        vus = {c for c in restants if re.search(re.escape(c) + r"(/|\s|$)", t)}
        pris |= vus
        restants -= vus
    return pris


def attend_libre(liste, secs, dire=print, pas=5):
    """Attend (secs au plus) que `liste()` (PID des Dashboards) soit vide quand ils sont à d'autres sessions. Rend None si la
    place est libre, sinon la raison ; un Dashboard de cette copie n'est jamais attendu : il est resté d'un essai d'ici."""
    fin, dit = time.time() + secs, False
    while True:
        miens, autres = partage(liste())
        if miens:
            return f"un Dashboard de cette copie tourne déjà (pid {', '.join(map(str, miens))}) : « xd banc fin <nom> » ou « xd clean »"
        if not autres:
            return None
        qui = ", ".join(f"pid {p}, {a}" for p, a in autres)
        if time.time() >= fin:
            return f"un Dashboard d'une autre session tourne ({qui}) : ne pas l'arrêter, réessayer plus tard"
        if not dit:
            dire(f"un Dashboard d'une autre session tourne ({qui}) : attente, {secs:.0f} s au plus")
            dit = True
        time.sleep(pas)
