#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rappel de budget de l'agent xd-re (hook PostToolUse) : à 120 outils lancés, puis tous les 40, rendre la main. Ne bloque rien."""
import json
import os
import re
import sys
import tempfile

SEUIL, PAS = int(os.environ.get("XD_BUDGET") or 120), 40


def rappel(entree, dossier):
    """Compte un outil pour cet agent ; texte à injecter, ou None."""
    cle = re.sub(r"[^A-Za-z0-9_-]", "", str(entree.get("agent_id") or entree.get("session_id") or "x"))
    chemin = os.path.join(dossier, f"xd-re-budget-{cle}")
    with open(chemin, "a") as f:        # 1 octet par outil : des outils lancés ensemble ne s'écrasent pas
        f.write(".")
    n = os.path.getsize(chemin)
    if n < SEUIL or (n - SEUIL) % PAS:
        return None
    return (f"Budget: {n} tool calls. Update the AVANCEMENT notes, finish the current measurement, then hand back "
            "(done, measured, rejected, next step, notes path): a fresh agent continues with a small context.")


def main():
    texte = rappel(json.load(sys.stdin), tempfile.gettempdir())
    if texte:
        print(json.dumps({"hookSpecificOutput": {"hookEventName": "PostToolUse", "additionalContext": texte}}))


if __name__ == "__main__":
    main()
