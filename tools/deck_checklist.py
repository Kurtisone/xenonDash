#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checklist de validation Deck : journal de session -> rapport JSON -> tableau de docs/REPRISE.md.

  deck_checklist.py analyse <journal> [--ask] [--out rapport.json]   détecte ce que le journal prouve ; --ask interroge sur le reste
  deck_checklist.py doc <rapport.json> [--apply] [--reprise docs/REPRISE.md]   lignes du tableau « Deck validation checklist »

Résultat d'un item : ok | ko | inconnu (rien d'observable, ou pas essayé). Détection = lignes du journal toujours actives ;
les items sans signal dans le journal (gestes, écrans) sont `manuel` : réponse o/n/passer en fin de session.
Utilisé seul par l'AppRun (`--checklist`, pas de dépendance hors bibliothèque standard) et par `tools/xd deck-report`.
"""
import argparse
import datetime
import json
import os
import re
import sys

# clé, libellé, ligne du tableau REPRISE.md (préfixe) ; "auto" = détecté par detecte(), "manuel" = demandé
ITEMS = [
    ("audio_micros", "micros : trames remises à XAM", "Audio: mics", "auto", "mettre « Xbox » et parler"),
    ("calibration_audio", "calibration audio", "Audio calibration", "manuel", "lancer la calibration audio (Paramètres)"),
    ("cadence", "squelettes : trames nouvelles/s", "Skeleton cadence", "auto", "se tenir 2-3 m devant le capteur, bras écartés"),
    ("vague_hub", "vague -> Hub", "Wave", "manuel", "lever la main / faire un signe : le Hub s'ouvre-t-il ?"),
    ("tuner", "Tuner", "Tuner / Sign in / OOBE wave", "manuel", "ouvrir le Tuner (image, angle, détection)"),
    ("signin", "Kinect Sign in", "Tuner / Sign in / OOBE wave", "manuel", "ouvrir Sign in main levée : poignées, curseur, choix de profil"),
    ("oobe", "OOBE : vague", "Tuner / Sign in / OOBE wave", "manuel", "OOBE (DASH_FIRSTUSE=1) : étape « Wave »"),
    ("avatar", "éditeur d'avatar", "Avatar editor", "auto", "ouvrir l'éditeur d'avatar (Customize)"),
    ("jeu_sans_recompilation", "KA sans recompilation à chaque lancement", "Games: KA no recompile", "manuel", "lancer Kinect Adventures! deux fois"),
    ("sans_gel", "pas de gel ni d'arrêt", None, "auto", ""),
]
CADENCE_CIBLE = 25.0  # trames nouvelles/s ; cible du projet 30


def detecte(chemin):
    """Résultats automatiques {clé: (état, preuve)} depuis un journal de session."""
    micro, cadence, suivi, pres, gels, stops, avatar, lancements = [], [], [], [], 0, 0, 0, 0
    with open(chemin, errors="replace") as f:
        for l in f:
            if "dash starting" in l:
                lancements += 1
            if "[kinect] micro : trames remises à XAM" in l:
                m = re.search(r"remises à XAM ([\d.]+)/s", l)
                if m:
                    micro.append(float(m.group(1)))
            if "[nui] cadence" in l:
                m = re.search(r"([\d.]+) trames nouvelles/s, joueur suivi ([\d.]+) %(?:, ([\d.]+) presentations/s)?", l)
                if m:
                    cadence.append(float(m.group(1)))
                    suivi.append(float(m.group(2)))
                    pres.append(float(m.group(3)) if m.group(3) else None)
            if "[gel]" in l and "n'appelle plus" in l:
                gels += 1
            if "[critical]" in l or "[FATAL]" in l or "*** STOP" in l:
                stops += 1
            if "[avatar] XamLaunchAvatarEditor" in l or "XdfLaunchNewImageFromCache(AvatarEditor.xex)" in l:
                avatar += 1
    r = {}
    if micro:
        r["audio_micros"] = ("ok" if max(micro) > 0 else "ko", f"max {max(micro):.1f} trames/s ({len(micro)} mesures)")
    if cadence:
        mx = max(cadence)
        p = pres[cadence.index(mx)]
        r["cadence"] = ("ok" if mx >= CADENCE_CIBLE else "ko", f"max {mx:.1f} trames/s (cible 30)" + (f" pour {p:.1f} présentations/s" if p is not None else "") + f", suivi max {max(suivi):.0f} %")
    if avatar:
        r["avatar"] = ("ok", f"{avatar} ligne(s) de lancement de l'éditeur (à confirmer à l'écran)")
    r["sans_gel"] = ("ko" if gels or stops else "ok", f"{gels} gel(s) [gel], {stops} critique(s)/STOP")
    r["_lancements"] = ("inconnu", str(lancements))
    return r


def demande(items, deja):
    """Interroge sur les items manuels (terminal) : o / n / Entrée = passer."""
    out = {}
    if not sys.stdin.isatty():
        return out
    print("\nChecklist Deck : pour chaque point, o = fonctionne, n = ne fonctionne pas, Entrée = pas essayé")
    for cle, libelle, _, mode, geste in items:
        if mode != "manuel" or cle in deja:
            continue
        try:
            rep = input(f"  {libelle} ({geste}) ? [o/n/Entrée] ").strip().lower()
        except EOFError:
            break
        if rep in ("o", "oui", "y"):
            out[cle] = ("ok", "confirmé à la main")
        elif rep in ("n", "non"):
            out[cle] = ("ko", "signalé en échec à la main")
    return out


def c_analyse(a):
    if not os.path.isfile(a.journal):
        sys.exit(f"journal introuvable : {a.journal}")
    res = detecte(a.journal)
    if a.ask:
        res.update(demande(ITEMS, res))
    date = datetime.date.today().isoformat()
    rapport = {"date": date, "journal": os.path.basename(a.journal), "items": {}}
    for cle, libelle, ligne, mode, _ in ITEMS:
        etat, preuve = res.get(cle, ("inconnu", "aucun signal" if mode == "auto" else "non répondu"))
        rapport["items"][cle] = {"libelle": libelle, "ligne": ligne, "etat": etat, "preuve": preuve}
    sortie = a.out or re.sub(r"\.(log|txt)$", "", a.journal) + "-checklist.json"
    with open(sortie, "w", encoding="utf-8") as f:
        json.dump(rapport, f, ensure_ascii=False, indent=1)
    marque = {"ok": "✓", "ko": "✗", "inconnu": "?"}
    print(f"Checklist Deck {date} ({rapport['journal']}) :")
    for cle, it in rapport["items"].items():
        print(f"  {marque[it['etat']]} {it['libelle']} : {it['preuve']}")
    print(f"rapport : {sortie}  (à reporter dans docs/REPRISE.md : `tools/xd deck-report {sortie} --apply`)")


def etat_ligne(items):
    """État d'une ligne du tableau : ✗ si un item échoue, ✓ si tous réussissent, rien si l'un manque."""
    etats = [i["etat"] for i in items]
    if "ko" in etats:
        return "ko"
    if all(e == "ok" for e in etats):
        return "ok"
    return None


def lignes_tableau(rapport):
    """{préfixe de ligne REPRISE: texte d'état} pour les lignes dont tous les items sont tranchés."""
    par_ligne = {}
    for it in rapport["items"].values():
        if it["ligne"]:
            par_ligne.setdefault(it["ligne"], []).append(it)
    j, m = rapport["date"][8:10], rapport["date"][5:7]
    jr = rapport["journal"]
    out = {}
    for ligne, items in par_ligne.items():
        e = etat_ligne(items)
        if e == "ok":
            out[ligne] = f"✓ {j}/{m} ({jr})"
        elif e == "ko":
            ko = ", ".join(i["libelle"] for i in items if i["etat"] == "ko")
            out[ligne] = f"✗ {j}/{m} échec : {ko} ({jr})"
    return out


def c_doc(a):
    with open(a.rapport, encoding="utf-8") as f:
        rapport = json.load(f)
    maj = lignes_tableau(rapport)
    if not maj:
        print("rien de tranché : tableau inchangé")
        return
    with open(a.reprise, encoding="utf-8") as f:
        texte = f.read().split("\n")
    debut = next((i for i, l in enumerate(texte) if l.startswith("## Deck validation checklist")), None)
    if debut is None:
        sys.exit("section « Deck validation checklist » absente de " + a.reprise)
    touche = 0
    for i in range(debut, len(texte)):
        if i > debut and texte[i].startswith("## "):
            break
        m = re.match(r"\| (.+?) \| (.*) \|$", texte[i])
        if not m or m.group(1) in ("item", "---"):
            continue
        for pref, etat in maj.items():
            if m.group(1).startswith(pref):
                print(f"  {m.group(1)} : {m.group(2)}  ->  {etat}")
                texte[i] = f"| {m.group(1)} | {etat} |"
                touche += 1
                break
    if a.apply and touche:
        with open(a.reprise, "w", encoding="utf-8") as f:
            f.write("\n".join(texte))
        print(f"{touche} ligne(s) écrites dans {a.reprise}")
    elif touche:
        print("(simulation ; --apply pour écrire)")
    else:
        print("aucune ligne du tableau ne correspond")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("analyse")
    p.add_argument("journal")
    p.add_argument("--ask", action="store_true")
    p.add_argument("--out")
    p.set_defaults(fn=c_analyse)
    p = sp.add_parser("doc")
    p.add_argument("rapport")
    p.add_argument("--apply", action="store_true")
    p.add_argument("--reprise", default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "docs", "REPRISE.md"))
    p.set_defaults(fn=c_doc)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
