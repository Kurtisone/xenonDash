# SPDX-License-Identifier: GPL-3.0-or-later
"""Bilan des tokens dépensés par Claude Code sur ce dépôt (`tools/xd tokens`), lu dans les transcripts locaux ; rien ne sort.

Coût en « équivalents » (tokens d'entrée neufs) : relecture du cache x 0,1, écriture x 1,25 (5 min) ou x 2 (1 h), sortie x 5.
Sert à comparer des périodes entre elles ; le prix propre à chaque modèle n'y est pas.
"""
import collections
import datetime
import glob
import json
import os
import re
import time

HAUT = 200_000      # au-delà, la relecture du contexte domine


def dossiers(depot, racine=None):
    """Transcripts du dépôt et de ses worktrees (Claude Code remplace tout caractère hors [A-Za-z0-9] par « - »)."""
    racine = racine or os.path.join(os.environ.get("CLAUDE_CONFIG_DIR") or os.path.expanduser("~/.claude"), "projects")
    base = os.path.join(racine, re.sub(r"[^A-Za-z0-9]", "-", depot))
    return [d for d in glob.glob(glob.escape(base) + "*") if d == base or d.startswith(base + "--claude-worktrees-")]


def poids(u):
    """(relecture, écriture, sortie) en équivalents, et contexte de l'appel."""
    lu, ecrit, neuf, sortie = (u.get(k) or 0 for k in ("cache_read_input_tokens", "cache_creation_input_tokens", "input_tokens", "output_tokens"))
    heure = (u.get("cache_creation") or {}).get("ephemeral_1h_input_tokens") or 0
    return (lu * 0.1, heure * 2 + (ecrit - heure) * 1.25 + neuf, sortie * 5), lu + ecrit + neuf


def agent(fichier):
    """Type d'agent d'un transcript de sous-agent, « session » pour une session principale."""
    if f"{os.sep}subagents{os.sep}" not in fichier:
        return "session"
    try:
        with open(fichier[:-6] + ".meta.json", encoding="utf-8") as f:
            return json.load(f).get("agentType") or "agent"
    except (OSError, ValueError):
        return "agent"


def appels(dirs, depuis):
    """Un appel au modèle par élément : date, session, agent, modèle, poids, contexte, outils lancés."""
    vus = {}
    for d in dirs:
        for f in glob.glob(os.path.join(glob.escape(d), "**", "*.jsonl"), recursive=True):
            if os.path.getmtime(f) < depuis:
                continue
            qui, session = agent(f), os.path.relpath(f, d).split(os.sep)[0].removesuffix(".jsonl")[:8]
            with open(f, encoding="utf-8", errors="replace") as h:
                for l in h:
                    if '"usage"' not in l:
                        continue
                    try:
                        o = json.loads(l)
                        m = o["message"]
                        t = datetime.datetime.fromisoformat(o["timestamp"].replace("Z", "+00:00")).timestamp()
                        usage, cle = m["usage"], m["id"]
                    except (ValueError, KeyError, TypeError):
                        continue
                    if t < depuis or o.get("type") != "assistant" or not usage:
                        continue
                    p, contexte = poids(usage)
                    if not contexte:
                        continue
                    a = vus.setdefault(cle, {"t": t, "session": session, "agent": qui, "passage": f, "modele": (m.get("model") or "?").removeprefix("claude-"),
                                             "outils": set()})
                    a["poids"], a["contexte"] = p, contexte     # un message est écrit en plusieurs lignes : la dernière fait foi
                    a["outils"] |= {b.get("id") for b in m.get("content") or [] if isinstance(b, dict) and b.get("type") == "tool_use"}
    return list(vus.values())


def resume(l):
    """Chiffres d'une période (liste d'appels)."""
    n = len(l)
    total = sum(sum(a["poids"]) for a in l)
    outils = [len(a["outils"]) for a in l if a["outils"]]
    return {"appels": n, "total": total, "contexte": sum(a["contexte"] for a in l) / n if n else 0,
            "haut": sum(sum(a["poids"]) for a in l if a["contexte"] > HAUT) / total if total else 0,
            "groupes": sum(x > 1 for x in outils) / len(outils) if outils else 0,
            "opus": sum(sum(a["poids"]) for a in l if a["agent"] != "session" and a["modele"].startswith("opus")) / total if total else 0,
            "parts": [sum(a["poids"][i] for a in l) / total if total else 0 for i in range(3)]}


def passages(l, agent, seuil=150):
    """(nombre de passages d'un agent, appels par passage médian, part de son coût dans les passages de plus de `seuil` appels)."""
    p = collections.defaultdict(list)
    for a in l:
        if a["agent"] == agent:
            p[a["passage"]].append(sum(a["poids"]))
    if not p:
        return 0, 0, 0
    tailles = sorted(len(x) for x in p.values())
    return len(p), tailles[len(tailles) // 2], sum(sum(x) for x in p.values() if len(x) > seuil) / sum(map(sum, p.values()))


def tete(l, cle, n):
    c, k = collections.Counter(), collections.Counter()
    for a in l:
        c[cle(a)] += sum(a["poids"])
        k[cle(a)] += 1
    total = sum(c.values()) or 1
    return "  ".join(f"{x} {v / total:.0%} ({k[x]})" for x, v in c.most_common(n))


def bilan(depot, jours=7, racine=None, maintenant=None):
    maintenant = maintenant or time.time()
    limite = maintenant - jours * 86400
    tout = appels(dossiers(depot, racine), limite - jours * 86400)
    apres, avant = [a for a in tout if a["t"] >= limite], [a for a in tout if a["t"] < limite]
    if not apres:
        print(f"aucun appel depuis {jours} jours")
        return 1
    A, B = resume(apres), resume(avant)
    print(f"{'':32}{f'{jours:g} derniers j':>16}{f'{jours:g} j d’avant':>16}")
    for nom, k, f in (("coût (M équivalents)", "total", lambda v: f"{v / 1e6:.1f}"), ("appels", "appels", str),
                      ("contexte moyen (k tokens)", "contexte", lambda v: f"{v / 1e3:.0f}"),
                      (f"coût à plus de {HAUT // 1000} k de contexte", "haut", "{:.0%}".format),
                      ("tours à plusieurs outils", "groupes", "{:.0%}".format), ("agents sur Opus, part du coût", "opus", "{:.0%}".format)):
        print(f"{nom:32}{f(A[k]):>16}{f(B[k]) if avant else '-':>16}")
    print("coût : " + ", ".join(f"{n} {v:.0%}" for n, v in zip(("relecture", "écriture", "sortie"), A["parts"])))
    print("modèles (appels) : " + tete(apres, lambda a: a["modele"], 5))
    print("agents (appels) : " + tete(apres, lambda a: a["agent"], 6))
    for nom, per in (("", apres), (" avant", avant)):
        n, mediane, longs = passages(per, "xd-re")
        if n:
            print(f"xd-re{nom} : {n} passages, {mediane} appels au médian, {longs:.0%} de son coût dans ceux de plus de 150 appels")
    print("sessions (appels) : " + tete(apres, lambda a: a["session"], 5))
    return 0
