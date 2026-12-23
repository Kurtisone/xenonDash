# SPDX-License-Identifier: GPL-3.0-or-later
"""Où passe le temps processeur d'un processus en marche (`xd jeu <jeu> profil`), sans droits particuliers ni reconstruction.

`perf` marche avec perf_event_paranoid=2 si l'événement est limité à l'espace utilisateur (cpu-clock:u) et la pile aussi
(--user-callchains). Le temps passé dans le noyau n'a donc pas de pile : il est donné par fil, avec les fautes de page."""
import collections
import os
import re
import shutil
import subprocess
import tempfile
import time

HORLOGE = "/sys/devices/system/clocksource/clocksource0/current_clocksource"
FREQUENCE = 1499        # premier : pas en phase avec une image


def fils(pid, duree):
    """[(tid, nom, % utilisateur, % système, fautes de page/s)] sur `duree` s, du plus actif au moins actif."""
    hz = os.sysconf("SC_CLK_TCK")

    def lit():
        r = {}
        for t in os.listdir(f"/proc/{pid}/task"):
            try:
                with open(f"/proc/{pid}/task/{t}/stat") as f:
                    nom, reste = f.read().split("(", 1)[1].rsplit(")", 1)
            except OSError:
                continue
            c = reste.split()
            r[int(t)] = nom, int(c[11]), int(c[12]), int(c[7])
        return r
    a, t0 = lit(), time.time()
    time.sleep(duree)
    b, d = lit(), time.time() - t0
    r = [(t, b[t][0], 100 * (b[t][1] - a[t][1]) / hz / d, 100 * (b[t][2] - a[t][2]) / hz / d, (b[t][3] - a[t][3]) / d) for t in b if t in a]
    return sorted(r, key=lambda x: -(x[2] + x[3]))


def court(symbole):
    """Symbole C++ sans arguments ni paramètres de patron : `native_gpu::Renderer::Draw`."""
    s = symbole.replace("(anonymous namespace)::", "").replace("operator()", "operator_appel")
    s = re.sub(r"\(.*?\)::", "::", s)            # lambda : garde le nom de la fonction qui la contient
    while (t := re.sub(r"<[^<>]*>", "", s)) != s:
        s = t
    s = s.split("(", 1)[0].replace("operator_appel", "()").strip()
    return s.split(" ")[-1] if " " in s and "operator" not in s else s


def piles(texte):
    """Sortie de `perf script -F ip,sym,dso` -> piles [(symbole ou "", binaire)], fonction en cours d'abord."""
    r = []
    for bloc in re.split(r"\n\s*\n", texte):
        p = []
        for l in bloc.splitlines():
            if m := re.match(r"\s*[0-9a-f]+ (.*) \(([^()]*(?:\([^()]*\))?)\)$", l):
                p.append(("" if m[1] == "[unknown]" else court(m[1].split("+0x")[0]), os.path.basename(m[2])))
        if p:
            r.append(p)
    return r


def nomme(pile):
    """Étiquette d'une pile : la fonction en cours ; dans une bibliothèque sans symboles, la bibliothèque et l'appelant connu."""
    (s, b), appelant = pile[0], next((x for x, _ in pile[1:] if x), "")
    if s and not b.startswith(("lib", "[")):
        return s
    return (f"{b}:{s}" if s else b) + (f" ← {appelant}" if appelant else "")


def resume(ps, pour="", n=18):
    """Lignes « % étiquette » ; avec `pour`, les chemins d'appel des piles qui contiennent ce motif."""
    if pour:
        r = re.compile(pour)
        ps = [p for p in ps if any(r.search(s or b) for s, b in p)]
        c = collections.Counter(" ← ".join(s or b for s, b in p[:7]) for p in ps)
    else:
        c = collections.Counter(nomme(p) for p in ps)
    total = sum(c.values())
    return [f"{100 * v / total:5.1f} %  {k[:200]}" for k, v in c.most_common(n) if v / total >= 0.005]


def profil(pid, duree=3.0, fil="", pour=""):
    """Affiche les fils actifs puis les fonctions du plus actif (ou de `fil` : numéro ou nom)."""
    f = fils(pid, 2)
    for t, nom, u, s, fautes in f[:8]:
        if u + s >= 1:
            print(f"  fil {t} {nom:15} {u + s:5.0f} % d'un cœur (utilisateur {u:.0f}, noyau {s:.0f}), {fautes:.0f} fautes de page/s")
    try:
        with open(HORLOGE) as h:
            source = h.read().strip()
    except OSError:
        source = "tsc"
    if source != "tsc":
        print(f"  ⚠ horloge « {source} » : chaque lecture de l'heure est un appel système (~1 µs ; ~20 ns sur une machine à TSC) → noyau gonflé ici")
    choisi = next((x for x in f if fil in (str(x[0]), x[1])), None) if fil else f[0]
    if not choisi:
        print(f"fil « {fil} » absent")
        return 1
    if not shutil.which("perf"):
        print("perf absent : fonctions non relevées")
        return 1
    with tempfile.TemporaryDirectory() as d:
        brut = os.path.join(d, "perf.data")
        e = subprocess.run(["perf", "record", "-F", str(FREQUENCE), "-e", "cpu-clock:u", "--user-callchains", "--call-graph", "dwarf,4096", "-o", brut,
                            "-t", str(choisi[0]), "--", "sleep", str(duree)], capture_output=True, text=True)
        if e.returncode or not os.path.exists(brut):
            print("perf a échoué : " + " ".join(e.stderr.split())[-300:])
            return 1
        texte = subprocess.run(["perf", "script", "-i", brut, "-F", "ip,sym,dso"], capture_output=True, text=True, errors="replace").stdout
    ps = piles(texte)
    print(f"fil {choisi[0]} {choisi[1]}, {len(ps)} relevés en {duree:g} s, temps utilisateur" + (f", chemins contenant « {pour} »" if pour else "") + " :")
    print("\n".join(resume(ps, pour)))
    return 0


if __name__ == "__main__":
    import argparse
    import sys
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("pid", type=int)
    a.add_argument("--secs", type=float, default=3)
    a.add_argument("--fil", default="")
    a.add_argument("--pour", default="", metavar="RE")
    a = a.parse_args()
    sys.exit(profil(a.pid, a.secs, a.fil, a.pour))
