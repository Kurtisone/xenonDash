#!/usr/bin/env python3
"""A/B des correctifs génériques ngpu/PM4 sur un parcours de jeu : une exécution de référence + une par correctif coupé.

usage : tools/fixup_ab.py <route.sh> [--nom ab] [--only RECTPIVOT,RB16...] [--out dir]
  <route.sh>  script de parcours acceptant `<session> --keep --env K=V` et laissant la session ouverte (tools/trials_route.sh)
  Pour chaque correctif de FIXUPS : route avec le correctif coupé (K=V), capture, écart à la référence (framecmp : écart moyen 0-255,
  part de pixels > 32). Écart ≈ bruit (voir `framecmp.py --noise`) = correctif sans effet sur ce jeu ; grand = il compte (regarder les PNG).
  Sortie : <out>/ref.png, <out>/<correctif>.png, tableau sur stdout, <out>/ab.json.
Nouveau correctif générique = 1 ligne dans FIXUPS (env qui le coupe) ; nouveau jeu = 1 script route (copie de trials_route.sh).
"""
import json
import os
import subprocess
import sys

ICI = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, ICI)
import framecmp  # noqa: E402

# nom → (variable qui COUPE le correctif, valeur, rôle)
FIXUPS = {
    "RECTPIVOT": ("DASH_NGPU_NORECTPIVOT", "1", "RECTLIST : sommet à angle droit en v1 → pivot v0"),
    "STENCILFACESWAP": ("DASH_NGPU_NOSTENCILFACESWAP", "1", "stencil : faces avant/arrière échangées si PA_SU_SC_MODE_CNTL bit 2 = 0"),
    "RB16": ("XD_PM4_RB16", "0", "relecture CPU des resolves k_16_16 (pyramide Hi-Z d'occlusion)"),
    "RESOLVE8888": ("DASH_NGPU_RESOLVE_SWAP8888", "1", "resolve k_8_8_8_8 swap=0 : mode 0 (sans échange R/B) ; coupé = ancien mode 3 (image de requêtes VT lue R/B inversés)"),
    "REGION": ("XD_PM4_NOREGION", "1", "copie PM4 partielle : région = fenêtre de scissor (image hôte de la région, pas pitch x hauteur) ; coupé = ancien comportement"),
    "INT1555": ("DASH_NGPU_NO1555INT", "1", "k_1_5_5_5 lu en entiers (champs 0..31 en demi-flottants) ; coupé = RGBA8 normalisé (Expand1555)"),
    "STENCIL": ("DASH_NGPU_NOSTENCIL", "1", "stencil entièrement coupé (témoin : doit changer l'image si le jeu l'utilise)"),
    "DEPTHTEST": ("DASH_NGPU_NODEPTHTEST", "1", "test de profondeur coupé (témoin)"),
}


def capture(route, nom, env, dest):
    """Lance la route avec env, copie la capture « route » de la session vers dest, arrête la session."""
    argv = [route, nom, "--keep"] + [x for kv in env for x in ("--env", kv)]
    r = subprocess.run(argv, capture_output=True, text=True)
    sys.stderr.write(r.stdout[-400:])
    radv = os.path.join(os.environ.get("XD_ROUTE_ROOT", os.path.dirname(ICI)), "tools", "radv.py")
    png = None
    for ligne in r.stdout.splitlines():
        if ligne.startswith("capture :"):
            png = ligne.split(":", 1)[1].strip()
    if png is None:
        base = os.path.expanduser("~/.cache/xenondash/radv")
        for racine, _, fichiers in os.walk(base):
            if os.path.basename(racine) == nom and "route.png" in fichiers:
                png = os.path.join(racine, "route.png")
    if r.returncode != 0 or not png or not os.path.exists(png):
        subprocess.run(["python3", radv, "sess", "stop", nom], capture_output=True)
        return False
    subprocess.run(["cp", png, dest])
    subprocess.run(["python3", radv, "sess", "stop", nom], capture_output=True)
    return True


def ecart(a, b):
    r, d = framecmp.compare(framecmp.load(a), framecmp.load(b))
    framecmp.write_png(os.path.splitext(b)[0] + "_diff.png", *d)
    return {"ecart_moyen": r["ecart_moyen"], "part_gt32": r["part_pixels_gt32"]}


def main(av):
    if not av or av[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    route = os.path.abspath(av[0])
    nom, sortie, seul = "ab", os.path.join("out", "xd", "ab"), None
    i = 1
    while i < len(av):
        if av[i] == "--nom":
            nom = av[i + 1]; i += 2
        elif av[i] == "--out":
            sortie = av[i + 1]; i += 2
        elif av[i] == "--only":
            seul = av[i + 1].split(","); i += 2
        else:
            print("argument inconnu :", av[i], file=sys.stderr)
            return 2
    os.makedirs(sortie, exist_ok=True)
    ref = os.path.join(sortie, "ref.png")
    print("[ab] référence")
    if not capture(route, nom, [], ref):
        print("ÉCHEC : la route de référence ne produit pas de capture", file=sys.stderr)
        return 1
    res = {}
    ref2 = os.path.join(sortie, "ref2.png")
    print("[ab] 2e référence (plancher de bruit)")
    if capture(route, nom, [], ref2):
        res["(bruit : ref vs ref2)"] = ecart(ref, ref2)
    for nomf, (var, val, role) in FIXUPS.items():
        if seul and nomf not in seul:
            continue
        dest = os.path.join(sortie, nomf + ".png")
        print(f"[ab] sans {nomf} ({var}={val})")
        if not capture(route, nom, [f"{var}={val}"], dest):
            res[nomf] = {"erreur": "route sans capture"}
            continue
        res[nomf] = ecart(ref, dest)
    json.dump(res, open(os.path.join(sortie, "ab.json"), "w"), indent=1, default=str)
    print(f"{'correctif':18} {'écart moy':>10} {'>32 %':>7}  rôle")
    roles = {k: v[2] for k, v in FIXUPS.items()}
    for nomf, r in res.items():
        print(f"{nomf:18} {r.get('ecart_moyen', '?')!s:>10} {100 * r['part_gt32'] if 'part_gt32' in r else '?'!s:>7}  {roles.get(nomf, r.get('erreur', ''))}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
