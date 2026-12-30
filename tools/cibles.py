#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Nom court -> XEX, image décodée, code C++ généré et rôles D3D connus : les outils (`xd desasm`, `xd jeu`, `tools/d3d_bench.py`)
prennent « dash », « hud@17559 », « 4D5308ED » ou « crackdown » au lieu de quatre chemins.

Écriture : images décodées dans `out/images/` seulement ; caches des jeux, assets et copie principale sont lus."""
import functools
import glob
import json
import os
import re
import subprocess
import sys
import tomllib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import d3d_match  # noqa: E402
import project_store  # noqa: E402
import recipe_util  # noqa: E402

RACINE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION = "2.0.13604.0"
ISOLE = os.path.abspath(os.environ.get("XD_JEUX") or os.path.join(RACINE, "out", "jeux"))      # XDG_DATA_HOME des essais (tools/jeu.py)
REFS = os.path.join(d3d_match.SIGDIR, "references.toml")


class Introuvable(Exception):
    pass


def racines():
    """Ce worktree, puis la copie principale (assets et code généré y sont souvent seuls)."""
    r = subprocess.run(["git", "-C", RACINE, "rev-parse", "--path-format=absolute", "--git-common-dir"], capture_output=True, text=True)
    principale = os.path.dirname(r.stdout.strip()) if r.returncode == 0 and r.stdout.strip() else RACINE
    return [RACINE] + ([principale] if os.path.realpath(principale) != os.path.realpath(RACINE) else [])


def lit_json(chemin):
    try:
        with open(chemin, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def recale(img):
    """Module dont la base PE (hud 10000000, dashnui 98000000) n'est pas l'adresse de chargement du XEX (en-tête 0x10201), celle du code et des
    pointeurs. Fait ici : `d3d_match.py` entre dans l'empreinte des recettes (jeux construits déclarés périmés)."""
    base = d3d_match.xex_options(img.xex_bytes).get(0x10201) if img.xex_bytes else None
    if base and base != img.base:
        img.base = base
        img._read_imports()
        img._pdata()


class Cible:
    def __init__(self, nom, xex, image=None, gen=None, cache=None, version=None, module=None, tid=None):
        self.nom, self.xex, self._gen, self.cache = nom, xex, gen, cache
        self.version, self.module, self.tid = version, module, tid
        self._image_path = image
        self._img = None

    @property
    def gen(self):
        """Dossier du code généré ; d'un jeu dont `project/` est rangé, extrait au premier usage."""
        if callable(self._gen):
            self._gen = self._gen()
        return self._gen

    @property
    def image_path(self):
        if not self._image_path:
            empreinte = recipe_util.sha256_file(self.xex)[:12]
            d = os.path.join(RACINE, "out", "images", f"{os.path.splitext(os.path.basename(self.xex))[0]}-{empreinte}")
            faits = glob.glob(os.path.join(d, "*.bin"))
            self._image_path = faits[0] if faits else d3d_match.decode_xex(self.xex, d)
        return self._image_path

    @property
    def img(self):
        if self._img is None:
            self._img = d3d_match.Image(self.image_path, xex=self.xex)
            recale(self._img)
        return self._img

    def roles(self):
        """{rôle: adresse} : adresses validées de references.toml, complétées par la dernière analyse du cache (≥ seuil)."""
        out = {}
        if self.cache:
            for r, v in lit_json(os.path.join(self.cache, "analysis.json")).get("roles", {}).items():
                if v.get("confidence", 0) >= d3d_match.MIN_CONFIDENCE:
                    out[r] = int(v["addr"], 16)
        for f in familles().values():
            if f.get("cible") in (self.tid, f"{self.module}@{self.version}"):
                out.update(f["roles"])
        return out


def familles():
    with open(REFS, "rb") as f:
        return tomllib.load(f)


def modules(version):
    """{nom: Cible} des modules d'un Dashboard : ceux du manifeste (avec code généré), puis les autres XEX de sa flash."""
    court = version.split(".")[2]
    out = {}
    for racine in racines():
        base = os.path.join(racine, "dashboards", version)
        for manifeste in ("dash_manifest.toml", "avatar/avatar_manifest.toml"):
            m = os.path.join(base, manifeste)
            if not os.path.isfile(m):
                continue
            with open(m, "rb") as f:
                t = tomllib.load(f)
            for e in [t.get("entrypoint", {})] + t.get("modules", []):
                xex = os.path.join(os.path.dirname(m), e.get("file_path", ""))
                nom = os.path.splitext(os.path.basename(xex))[0].lower()
                gen = os.path.join(os.path.dirname(m), e.get("out_directory_path", ""))
                gen = gen if glob.glob(os.path.join(gen, "*_init.cpp")) else None
                if os.path.isfile(xex) and (nom not in out or (gen and not out[nom].gen)):
                    out[nom] = Cible(f"{nom}@{court}", xex, gen=gen, version=court, module=nom)
        for xex in sorted(glob.glob(os.path.join(base, "assets", "*.xex")) + glob.glob(os.path.join(base, "assets", "flash", "*.xex"))):
            nom = os.path.splitext(os.path.basename(xex))[0].lower()
            out.setdefault(nom, Cible(f"{nom}@{court}", xex, version=court, module=nom))
    return out


def versions():
    return sorted({os.path.basename(os.path.dirname(p)) for r in racines() for p in glob.glob(os.path.join(r, "dashboards", "*", "assets"))})


def dossiers_jeux():
    """Dossiers de données lus : essais isolés, installation de l'utilisateur, puis essais isolés de la copie principale."""
    out = [os.path.join(ISOLE, "xenondash"), recipe_util.data_home()] + [os.path.join(r, "out", "jeux", "xenondash") for r in racines()[1:]]
    return list(dict.fromkeys(map(os.path.abspath, out)))


def jeux():
    """Constructions du moteur de recettes ; par TitleID : code généré présent d'abord, puis la plus récente ; les autres sont `ancien`."""
    out = []
    par_tid = {}
    for base in dossiers_jeux():
        for s in glob.glob(os.path.join(base, "games", "*", "*", "source.json")):
            par_tid.setdefault(s.split(os.sep)[-3], []).append(os.path.dirname(s))
    for tid, revs in sorted(par_tid.items()):
        revs.sort(key=lambda c: (bool(glob.glob(os.path.join(c, "project", "generated", "*", "*_init.cpp")) or project_store.archive(c)),
                                 os.path.getmtime(os.path.join(c, "source.json"))), reverse=True)
        for i, cache in enumerate(revs):
            src = lit_json(os.path.join(cache, "source.json"))
            xex = src.get("xex")
            bins = glob.glob(os.path.join(cache, "image", "*.bin"))
            gen = next((os.path.dirname(p) for p in glob.glob(os.path.join(cache, "project", "generated", "*", "*_init.cpp"))), None)
            if not gen and project_store.archive(cache):   # le cache est lu, jamais écrit : extraction sous out/ de ce dépôt
                gen = functools.partial(project_store.generated, cache, os.path.join(ISOLE, ".genere", tid, os.path.basename(cache)))
            out.append(Cible(titre(tid, src), xex if xex and os.path.isfile(xex) else None, image=bins[0] if bins else None, gen=gen, cache=cache, tid=tid))
            out[-1].ancien = i > 0
    return out


def titre(tid, source):
    for racine in racines():
        r = os.path.join(racine, "games", tid, "recipe.toml")
        if os.path.isfile(r):
            with open(r, "rb") as f:
                t = tomllib.load(f)
            return t.get("title") or t.get("name") or t.get("game", {}).get("name") or tid
    nom = next((n for b in dossiers_jeux() if (n := lit_json(os.path.join(b, "library", "library.json")).get("games", {}).get(tid, {}).get("name"))), None)
    dossier = os.path.basename(source.get("game_dir") or "")
    return nom or (dossier if dossier and not dossier.startswith("src-") else tid)     # src-… : image extraite, sans nom


def mots(nom):
    return re.findall(r"[a-z0-9]+", nom.lower())


def trouve(nom):
    """Cible d'un nom : fichier .xex/.bin/.pe, module d'un Dashboard (`xam`, `dash@6770`), TitleID, mot, initiales ou partie du nom d'un jeu."""
    if os.path.isfile(nom):
        if nom.lower().endswith((".bin", ".pe")):
            return Cible(os.path.basename(nom), d3d_match.xex_of_image(nom), image=nom)
        return Cible(os.path.basename(nom), nom)
    base, _, v = nom.lower().partition("@")
    choix = [x for x in versions() if (v or VERSION.split(".")[2]) in x]
    if choix and base in (m := modules(choix[0])):
        return m[base]
    if v:
        raise Introuvable(f"module « {base} » absent du Dashboard {v} ; connus : {' '.join(sorted(modules(choix[0]))) if choix else 'aucun'}")
    tous = jeux()
    vus = []
    for test in (lambda j: j.tid.lower() == base, lambda j: base in mots(j.nom) or base == "".join(x[0] for x in mots(j.nom)),
                 lambda j: base in j.nom.lower()):
        vus = vus or [j for j in tous if not j.ancien and test(j)]
    if len(vus) == 1:
        return vus[0]
    if vus:
        raise Introuvable(f"« {nom} » désigne plusieurs jeux : " + ", ".join(f"{j.tid} ({j.nom})" for j in vus))
    raise Introuvable(f"cible « {nom} » inconnue. Modules : {' '.join(sorted(modules(choix[0]))) if choix else 'aucun'} (autre version : nom@6770) ; "
                      f"jeux : {', '.join(f'{j.tid} ({j.nom})' for j in tous if not j.ancien) or 'aucun'} ; ou un fichier .xex/.bin")


def par_adresse(adresse, version=VERSION):
    """Module du Dashboard dont l'image contient cette adresse (pile gdb où dash, xam et hud se mêlent)."""
    for c in modules(version).values():
        if not c.gen:
            continue
        lo, hi = plage(c)
        if lo <= adresse < hi:
            return c
    return None


def plage(c):
    """[début, fin[ de l'image d'un module d'après son code généré, sans décoder le XEX."""
    pch = glob.glob(os.path.join(c.gen, "*_pch.h"))
    t = open(pch[0], encoding="utf-8", errors="replace").read() if pch else ""
    b, n = re.search(r"RT_IMAGE_BASE\s+0x([0-9A-Fa-f]+)", t), re.search(r"RT_IMAGE_SIZE\s+0x([0-9A-Fa-f]+)", t)
    if not (b and n):
        i = c.img
        return i.base, i.base + len(i.data)
    return int(b.group(1), 16), int(b.group(1), 16) + int(n.group(1), 16)
