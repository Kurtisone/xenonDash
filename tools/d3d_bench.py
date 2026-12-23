#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Mesure du matcher D3D (tools/d3d_match.py) sur les images à adresses connues : à lancer avant et après tout changement de jetons, de
contrôles, de seuil ou de signature (~1 min).

Chaque image est analysée SANS les signatures tirées d'elle : c'est la situation d'un jeu jamais vu. Trois mesures :
  sûrs      rôles rendus au-dessus du seuil : justes, et FAUX (un seul interdit de livrer : il poserait un crochet sur la mauvaise fonction) ;
  interdit  la vraie fonction retirée des candidats, un rôle à la fois : ce que le matcher prendrait dans un jeu qui ne l'a pas ;
  champs    décalages du D3DDevice lus, comparés aux valeurs connues.
Code de sortie 1 si un rôle faux passe le seuil dans la première mesure ou si un rôle requis manque."""
import argparse
import collections
import concurrent.futures
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cibles  # noqa: E402
import d3d_match as m  # noqa: E402

# Jumelles octet pour octet à un registre près : la vraie absente, l'autre est prise. Sans vraie fonction à crocheter, aucun jeu n'est concerné.
JUMELLES = {("45410813", "DrawVertices"), ("4D5308ED", "DrawVertices")}


def par_image(refs):
    """{cible: [familles tirées de cette image]}"""
    out = collections.defaultdict(list)
    for nom, f in refs.items():
        if f.get("cible"):
            out[f["cible"]].append(nom)
    return dict(out)


def compte_roles(trouves, vrais, seuil=m.MIN_CONFIDENCE):
    """(justes au-dessus du seuil, [(rôle, confiance)] faux au-dessus, [(rôle, confiance ou None)] manqués) ; `trouves` = {rôle: (adresse, confiance)}."""
    justes = sum(1 for r, a in vrais.items() if r in trouves and trouves[r][0] == a and trouves[r][1] >= seuil)
    faux = [(r, trouves[r][1]) for r, a in vrais.items() if r in trouves and trouves[r][0] != a and trouves[r][1] >= seuil]
    rates = [(r, trouves[r][1] if r in trouves and trouves[r][0] == a else None) for r, a in vrais.items()
             if r not in trouves or trouves[r][0] == a and trouves[r][1] < seuil or trouves[r][0] != a and trouves[r][1] < seuil]
    return justes, faux, rates


def mesure(cible, familles):
    refs = cibles.familles()
    try:
        img = cibles.trouve(cible).img
    except (cibles.Introuvable, OSError) as e:
        return cible, str(e).split(".")[0]
    vrais, champs = {}, {}
    for f in familles:
        vrais.update(refs[f]["roles"])
        champs.update({k: v[1] for k, v in refs[f].get("fields", {}).items()})
    sigs = m.load_signatures(m.SIGDIR, familles)
    mt = m.Matcher(img, sigs)
    roles, viviers = m.candidate_pools(mt)
    trouves = {r: (x["addr"], x["confidence"]) for r, x in m.assign_roles(mt, roles, viviers).items()}
    interdits = []
    for r, a in vrais.items():
        if r in viviers:
            x = m.assign_roles(mt, roles, {k: [e for e in v if e["addr"] != a] if k == r else v for k, v in viviers.items()}).get(r)
            if x and x["addr"] != a:
                interdits.append((r, x["confidence"], f"{x['addr']:08X}"))
    rapport = m.analyze(img, sigs)
    lus = rapport["offsets"]
    return cible, {"familles": familles, "vrais": vrais, "trouves": trouves, "interdits": interdits,
                   "requis": [r for r in m.REQUIRED_ROLES if trouves.get(r, (0, 0))[1] < m.MIN_CONFIDENCE], "admis": rapport["supported"],
                   "champs": (sum(lus.get(k) == v for k, v in champs.items()), {k: (v, lus[k]) for k, v in champs.items() if k in lus and lus[k] != v}, len(champs)),
                   "bloc": rapport["layout"].get("fetch_constants"), "bloc_lu": "constant_block" in rapport["offset_sources"]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cibles", nargs="*", help="images à mesurer (défaut : toutes celles de references.toml présentes sur la machine)")
    ap.add_argument("-v", action="store_true", help="aussi les rôles justes sous le seuil")
    ap.add_argument("--json", metavar="F", help="mesures complètes, pour comparer deux versions")
    a = ap.parse_args()
    images = {c: f for c, f in par_image(cibles.familles()).items() if not a.cibles or c in a.cibles}
    tout, echec, mesures = collections.Counter(), False, {}
    with concurrent.futures.ProcessPoolExecutor(max_workers=max(1, min(len(images), (os.cpu_count() or 2) - 2))) as ex:
        for cible, r in ex.map(mesure, images, images.values()):
            if isinstance(r, str):
                print(f"{cible:11} absente de cette machine ({r})")
                continue
            mesures[cible] = r
            justes, faux, rates = compte_roles(r["trouves"], r["vrais"])
            pris = [x for x in r["interdits"] if x[1] >= m.MIN_CONFIDENCE]
            bon, mauvais, total = r["champs"]
            tout.update(vrais=len(r["vrais"]), justes=justes, faux=len(faux), pris=len(pris))
            echec |= bool(faux or r["requis"] or mauvais)
            print(f"{cible:11} sans {'+'.join(r['familles'])} : {justes}/{len(r['vrais'])} rôles sûrs et justes, {len(faux)} FAUX ; requis "
                  f"{len(m.REQUIRED_ROLES) - len(r['requis'])}/{len(m.REQUIRED_ROLES)} ; champs {bon}/{total}, {len(mauvais)} faux ; bloc des constantes "
                  f"{r['bloc']:#x}{'' if r['bloc_lu'] else ' (supposé)'} ; {'admis' if r['admis'] else 'REFUSÉ'}")
            for titre, l in (("FAUX au-dessus du seuil", faux), ("requis absents", r["requis"]), ("champs faux (vrai, lu)", mauvais),
                             ("pris à la place d'une fonction absente", [f"{x[0]} {x[2]} {x[1]:.2f}" + (" (jumelle connue)" if (cible, x[0]) in JUMELLES else "") for x in pris]),
                             ("sous le seuil", [f"{n} {'mauvais candidat ou aucun' if c is None else f'{c:.2f}'}" for n, c in rates] if a.v else None)):
                if l:
                    print(f"    {titre} : {l}")
    print(f"total : {tout['justes']}/{tout['vrais']} rôles sûrs et justes, {tout['faux']} faux, {tout['pris']} pris à la place d'une fonction absente")
    if a.json:
        with open(a.json, "w", encoding="utf-8") as f:
            json.dump(mesures, f, indent=1)
    return int(echec)


if __name__ == "__main__":
    sys.exit(main())
