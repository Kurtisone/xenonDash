#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bibliothèque de jeux de XenonDash : inventaire du dossier de jeux de l'utilisateur.

  game_library.py init [--dir D]                  crée le dossier de jeux (et LISEZMOI.txt) s'il manque
  game_library.py scan [--dir D] [--out O] [--content C] [--force] [--json]
                                                  identifie les jeux, écrit games.auto.toml, icons/, library.json ;
                                                  --content : copie les DLC trouvés dans le disque dur de la console
  game_library.py list [--out O] [--json]         affiche le dernier inventaire

Dossier de jeux : $XENONDASH_GAMES_DIR, sinon ~/XenonDash/Games. Sortie : ${XDG_DATA_HOME:-~/.local/share}/xenondash/library/.
Aucun fichier du dossier de jeux n'est modifié : l'inventaire référence les sources par chemin absolu. Seuls les DLC sont
copiés, dans le dossier Content donné par --content (voir install_dlc).
Formats : voir tools/xcontainer.py et docs/jeux.md.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xcontainer as xc  # noqa: E402

SCHEMA = 3
MAX_DEPTH = 8
ICON_LIMIT = 16 * 1024
DLC_TYPE = 0x2                                              # contenu Marketplace
DLC_NAME = re.compile(r"[0-9A-Za-z_-][0-9A-Za-z_.-]{0,41}")   # nom de contenu : 42 caractères au plus
README = """XenonDash : dossier de jeux

Deposez ici vos jeux Xbox 360, tels quels, dans n'importe quel sous-dossier :
  - un dossier de jeu extrait (contenant default.xex) ;
  - une image disque ISO (XDVDFS, XGD1/XGD2/XGD3) ;
  - un paquet STFS (LIVE / PIRS / CON : jeux Xbox Live Arcade, demos...) ;
  - un jeu Games on Demand (le fichier d'en-tete et son dossier <nom>.data) ;
  - un fichier default.xex seul ;
  - une arborescence de disque dur (<TitleID>/<type>/<paquet>).

Le format est reconnu par le contenu des fichiers, pas par leur extension. Les liens symboliques sont suivis.
Aucun fichier de ce dossier n'est modifie. Le Dashboard Kinect 13604 (Game Library > My Games) voit les jeux au lancement
(l'inventaire est refait automatiquement ; seuls les fichiers nouveaux ou changes sont relus).

Contenus telechargeables (DLC) : deposez les paquets ici aussi (deja extraits de leur archive zip ou rar). Ils sont
copies dans le disque dur de la console, ou le jeu les trouve. Un DLC supprime depuis le Stockage du Dashboard n'est
pas recopie ; pour le reinstaller, retirez-le de ce dossier, attendez un scan, puis remettez-le.

Les sauvegardes, mises a jour de titre ou du systeme ne sont pas prises en charge : elles sont ignorees et signalees
dans le rapport de l'inventaire.
"""

PREFERENCE = {"dir": 0, "xex": 1, "xdvdfs": 2, "god": 2, "stfs": 3}


def games_dir(arg=None):
    return os.path.abspath(os.path.expanduser(
        arg or os.environ.get("XENONDASH_GAMES_DIR") or "~/XenonDash/Games"))


def library_dir(arg=None):
    base = os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share")
    return os.path.abspath(os.path.expanduser(arg or os.path.join(base, "xenondash", "library")))


def init(d=None):
    d = games_dir(d)
    os.makedirs(d, exist_ok=True)
    readme = os.path.join(d, "LISEZMOI.txt")
    created = not os.path.exists(readme)
    if created:
        with open(readme, "w", encoding="utf-8") as f:
            f.write(README)
    return {"games_dir": d, "readme": readme, "readme_created": created}


# ---------------------------------------------------------------------------------------------
# Découverte
# ---------------------------------------------------------------------------------------------
def discover(root):
    """[(chemin, 'dir'|'file'|'nom')] : dossiers de jeu (default.xex) et fichiers candidats. 'nom' : nom qui n'est pas en UTF-8 (vieille
    archive, copie d'une carte FAT) : ni l'inventaire (JSON) ni games.auto.toml ne peuvent le porter ; chemin affichable, signalé."""
    out, seen = [], set()

    def walk(d, depth):
        rp = os.path.realpath(d)
        if rp in seen:
            return
        seen.add(rp)
        try:
            names = sorted(os.listdir(d))
        except OSError:
            return
        for n in names:
            p = os.path.join(d, n)
            if n.startswith("."):
                continue
            try:
                n.encode()
            except UnicodeEncodeError:
                out.append((os.fsencode(p).decode("utf-8", "replace"), "nom"))
                continue
            try:
                isdir = os.path.isdir(p)
            except OSError:
                continue
            if isdir:
                if xc.default_xex(p):
                    out.append((p, "dir"))
                elif n.lower().endswith(".data") and os.path.isfile(p[:-5]):
                    continue                       # données d'un jeu Games on Demand : lues via l'en-tête
                elif depth < MAX_DEPTH:
                    walk(p, depth + 1)
            elif n != "LISEZMOI.txt":
                out.append((p, "file"))

    if xc.default_xex(root):
        out.append((root, "dir"))
    else:
        walk(root, 0)
    return out


def stat_sig(paths):
    sig = []
    for p in paths:
        try:
            st = os.stat(p)
            sig.append([p, st.st_size, st.st_mtime_ns])
        except OSError:
            sig.append([p, -1, -1])
    return sig


def sig_valid(sig):
    return bool(sig) and stat_sig([s[0] for s in sig]) == sig


# ---------------------------------------------------------------------------------------------
# Identification d'une source
# ---------------------------------------------------------------------------------------------
def version_key(v):
    try:
        return tuple(int(x) for x in v.split("."))
    except ValueError:
        return (0,)


def game_type(content_type, title_type=None):
    """Catégorie dans la Games Library : le type du paquet, sinon le type de titre du XEX (dossier, ISO, GOD)."""
    by_package = {0x80000: "demo", 0xD0000: "arcade", 0xE0000: "xna"}.get(content_type)
    return by_package or {2: "demo", 3: "arcade"}.get(title_type, "game")


def identify_source(path, kind):
    """Renvoie (enregistrement, icône | None). Enregistrement : kind = game | dlc | not_game | unknown | error."""
    rec = {"source": path}
    if kind == "nom":
        return {**rec, "kind": "error", "error": "nom illisible (il n'est pas en UTF-8) : renommer le fichier ou le dossier"}, None
    try:
        fmt = "dir" if kind == "dir" else xc.detect_file(path)
    except OSError as e:
        return {**rec, "kind": "error", "error": str(e)}, None
    if fmt is None:
        return {**rec, "kind": "unknown"}, None
    if fmt == "god-sans-data":
        return {**rec, "kind": "error", "format": "god", "error": "en-tête Games on Demand sans dossier .data"}, None
    rec["format"] = fmt
    c = None
    try:
        c = xc.open_container(path)
        meta = c.metadata()
        ctype = meta.get("content_type")
        if ctype is not None:
            rec["content_type"] = f"0x{ctype:X}"
            rec["content_type_name"] = meta.get("content_type_name")
        tid = meta.get("title_id")
        if fmt == "stfs" and ctype == DLC_TYPE and tid != "00000000" and not tid.startswith("FFFE"):
            return {**rec, "kind": "dlc", "title_id": tid, "content_id": meta["content_id"],
                    "name": meta.get("display_name") or os.path.basename(path)}, None
        if ctype is not None and ctype not in xc.GAME_TYPES:
            return {**rec, "kind": "not_game", "title_id": meta.get("title_id"),
                    "reason": f"contenu de type {meta.get('content_type_name')} (pas un jeu)"}, None
        x = c.xex_info()
        if x is None:
            names = {f["name"].lower() for f in c.list()} if c.format != "dir" else set()
            reason = "pas de default.xex"
            if "default.xbe" in names:
                reason = "jeu Xbox d'origine (default.xbe), non pris en charge"
            elif "default.xexp" in names:
                reason = "mise à jour de titre (default.xexp)"
            return {**rec, "kind": "not_game", "title_id": meta.get("title_id"), "reason": reason}, None
        if not x["is_title"] or x["title_id"] in ("00000000",) or x["title_id"].startswith("FFFE"):
            return {**rec, "kind": "not_game", "title_id": x["title_id"],
                    "reason": "module système ou bibliothèque (pas un titre)"}, None
        name, icon, origin = c.title_data()
        rec.update({
            "kind": "game", "title_id": x["title_id"], "name": name or f"Titre {x['title_id']}",
            "name_origin": origin or "TitleID", "media_id": x["media_id"], "version": x["version"],
            "base_version": x["base_version"], "disc_number": x["disc_number"],
            "type": game_type(ctype, c.title_type), "icon_bytes": len(icon) if icon else 0,
        })
        rec["sig"] = stat_sig(c.signature_files())
        return rec, icon
    except Exception as e:      # un fichier corrompu ne fait jamais échouer le scan
        return {**rec, "kind": "error", "error": f"{type(e).__name__}: {e}"}, None
    finally:
        if c:
            c.close()


def src_hash(path):
    return hashlib.sha1(path.encode()).hexdigest()[:16]


def atomic_write(path, data):
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode("utf-8"))
    os.replace(tmp, path)


# ---------------------------------------------------------------------------------------------
# Inventaire
# ---------------------------------------------------------------------------------------------
def load_library(out=None):
    try:
        with open(os.path.join(library_dir(out), "library.json"), encoding="utf-8") as f:
            lib = json.load(f)
        return lib if lib.get("schema") == SCHEMA else None
    except (OSError, ValueError):
        return None


def install_dlc(sources, content):
    """Copie les DLC dans <content>/0000000000000000/<TitleID>/00000002/, où XAM les énumère pour le jeu. Les copies faites
    sont notées dans <content>/../dlc.json tant que la source reste dans le dossier de jeux : un DLC supprimé depuis le
    Stockage du Dashboard ne revient pas. `content` None : les DLC sont seulement listés."""
    state = os.path.join(os.path.dirname(content), "dlc.json") if content else None
    done = {}
    if state:
        try:
            with open(state, encoding="utf-8") as f:
                done = json.load(f)
        except (OSError, ValueError):
            pass
    items, seen = [], {}
    for path, r in sorted(sources.items()):
        if r["kind"] != "dlc":
            continue
        tid, key = r["title_id"], f"{r['title_id']}/{r['content_id']}"
        if key in seen:
            continue                                        # même contenu déposé deux fois
        name = os.path.basename(path)
        if not DLC_NAME.fullmatch(name):
            name = r["content_id"] + tid[:2]
        item = {"source": path, "title_id": tid, "name": r["name"], "status": "trouvé", "path": None}
        items.append(item)
        seen[key] = name
        if not content:
            continue
        dest = os.path.join(content, "0000000000000000", tid, f"{DLC_TYPE:08X}", name)
        item["path"] = dest
        if os.path.exists(dest):
            item["status"] = "installé"
        elif key in done:
            item["status"] = "supprimé"
            continue
        else:
            part = os.path.join(content, ".dlc.part")       # hors des dossiers énumérés tant que la copie est incomplète
            try:
                os.makedirs(os.path.dirname(dest), exist_ok=True)
                shutil.copyfile(path, part)
                os.replace(part, dest)
            except OSError as e:
                item["status"], item["error"] = "erreur", str(e)
                if os.path.exists(part):
                    os.remove(part)
                continue
            item["status"] = "copié"
        done[key] = name
    if state:
        kept = {k: v for k, v in done.items() if k in seen}
        if kept or os.path.exists(state):
            os.makedirs(os.path.dirname(state), exist_ok=True)
            atomic_write(state, json.dumps(kept, indent=1))
    return items


def scan(gdir=None, out=None, force=False, content=None):
    gdir, out = games_dir(gdir), library_dir(out)
    t0 = time.time()
    os.makedirs(os.path.join(out, "icons", ".cache"), exist_ok=True)
    prev = {} if force else (load_library(out) or {}).get("sources", {})
    cache_icons = os.path.join(out, "icons", ".cache")
    sources, reused = {}, 0
    for path, kind in discover(gdir) if os.path.isdir(gdir) else []:
        old = prev.get(path)
        icon_file = os.path.join(cache_icons, src_hash(path) + ".png")
        # une erreur est toujours relue : ce qui la corrige (dossier .data copié après l'en-tête...) ne change pas la signature
        if old and old["kind"] != "error" and old.get("kind_hint") == kind and sig_valid(old.get("sig")) and (
                old["kind"] != "game" or not old.get("icon_bytes") or os.path.isfile(icon_file)):
            sources[path] = old
            reused += 1
            continue
        rec, icon = identify_source(path, kind)
        rec["kind_hint"] = kind
        if "sig" not in rec:
            rec["sig"] = stat_sig([xc.default_xex(path) or path] if kind == "dir" else [path])
        if icon:
            atomic_write(icon_file, icon)
        elif os.path.isfile(icon_file):
            os.remove(icon_file)
        sources[path] = rec

    # Un jeu = un TitleID : la meilleure source (version la plus haute, puis format) devient la principale.
    by_title = {}
    for path, r in sources.items():
        if r["kind"] == "game":
            by_title.setdefault(r["title_id"], []).append(r)
    games = {}
    os.makedirs(os.path.join(out, "icons"), exist_ok=True)
    for tid, lst in sorted(by_title.items()):
        lst.sort(key=lambda r: (tuple(-v for v in version_key(r["version"])), PREFERENCE.get(r["format"], 9),
                                r["source"]))
        best = lst[0]
        g = {k: best[k] for k in ("title_id", "name", "name_origin", "format", "source", "type", "media_id",
                                  "version", "base_version", "disc_number", "icon_bytes")}
        if best.get("content_type"):
            g["content_type"] = best["content_type"]
        icon_src = os.path.join(cache_icons, src_hash(best["source"]) + ".png")
        icon_dst = os.path.join(out, "icons", f"{tid}.png")
        if best["icon_bytes"] and os.path.isfile(icon_src):
            shutil.copyfile(icon_src, icon_dst)
            g["icon"] = icon_dst
            g["icon_oversize"] = best["icon_bytes"] > ICON_LIMIT
        else:
            g["icon"] = None
            if os.path.isfile(icon_dst):
                os.remove(icon_dst)
        g["alternates"] = [{k: r.get(k) for k in ("source", "format", "version", "media_id", "disc_number")}
                           for r in lst[1:]]
        games[tid] = g
    # icônes de jeux disparus
    for f in os.listdir(os.path.join(out, "icons")):
        if f.endswith(".png") and f[:-4] not in games:
            os.remove(os.path.join(out, "icons", f))
    live = {src_hash(p) + ".png" for p, r in sources.items() if r["kind"] == "game"}
    for f in os.listdir(cache_icons):
        if f not in live:
            os.remove(os.path.join(cache_icons, f))

    # dossier de jeux absent (carte SD retirée...) : ne rien installer, et surtout ne pas oublier les DLC supprimés
    content = os.path.abspath(content) if content and os.path.isdir(gdir) else None
    lib = {
        "schema": SCHEMA, "scanned_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "scan_seconds": round(time.time() - t0, 3),
        "games_dir": gdir, "out_dir": out, "sources_reused": reused, "sources_total": len(sources),
        "games": games,
        "dlc": install_dlc(sources, content),
        "not_games": [{"source": r["source"], "format": r.get("format"), "title_id": r.get("title_id"),
                       "reason": r["reason"]} for r in sources.values() if r["kind"] == "not_game"],
        "errors": [{"source": r["source"], "format": r.get("format"), "error": r["error"]}
                   for r in sources.values() if r["kind"] == "error"],
        "unrecognized": [r["source"] for r in sources.values() if r["kind"] == "unknown"],
        "sources": sources,
    }
    atomic_write(os.path.join(out, "library.json"), json.dumps(lib, indent=1, ensure_ascii=False))
    atomic_write(os.path.join(out, "games.auto.toml"), render_toml(games))
    return lib


def tq(s):
    """Chaîne TOML (chaîne de base) : json.dumps produit des échappements valides en TOML."""
    return json.dumps(s, ensure_ascii=False)


def render_toml(games):
    lines = ["# Généré par tools/game_library.py (inventaire du dossier de jeux) : ne pas modifier, il est refait à chaque scan.",
             "# Même format que games.toml ; le Dashboard le fusionne avec games.toml (celui-ci l'emporte).",
             "library = true", ""]
    for tid, g in sorted(games.items()):
        lines.append(f"[game.{tid}]")
        lines.append(f"name = {tq(g['name'])}")
        lines.append(f"recipe = {tq(g['source'])}")
        lines.append(f"type = {tq(g['type'])}")
        if g.get("icon"):
            lines.append(f"icon = {tq(g['icon'])}")
        lines.append(f"format = {tq(g['format'])}")
        lines.append(f"media_id = {tq(g['media_id'])}")
        lines.append(f"version = {tq(g['version'])}")
        lines.append("")
    return "\n".join(lines)


# ---------------------------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------------------------
def print_report(lib):
    g = lib["games"]
    print(f"{len(g)} jeu(x) dans {lib['games_dir']} ({lib['sources_total']} sources, {lib['sources_reused']} en cache, "
          f"{lib['scan_seconds']} s)")
    print_table(g)
    for d in lib["dlc"]:
        print(f"  DLC     {d['title_id']} {d['name']} : {d['status']}" + (f" ({d['error']})" if d.get("error") else ""))
    for label, items, fmt in (("ignoré ", lib["not_games"], lambda n: f"{n['source']} : {n['reason']}"),
                              ("erreur ", lib["errors"], lambda e: f"{e['source']} : {e['error']}"),
                              ("inconnu", lib["unrecognized"], lambda u: u)):
        for it in items[:10]:
            print(f"  {label} {fmt(it)}")
        if len(items) > 10:
            print(f"  {label} ... et {len(items) - 10} autres (library.json)")
    for t, x in g.items():
        if x.get("icon_oversize"):
            print(f"  icône > 16 Ko ({x['icon_bytes']} octets, conservée telle quelle) : {t}")
    print(f"écrit : {os.path.join(lib['out_dir'], 'games.auto.toml')}")


def print_table(games):
    for tid, g in sorted(games.items()):
        print(f"  {tid}  {g['name'][:32]:32}  {g['format']:6}  {g['version']:10}  {g['source']}")


def main(argv=None):
    ap = argparse.ArgumentParser(description="Bibliothèque de jeux XenonDash")
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("init"); s.add_argument("--dir"); s.add_argument("--json", action="store_true")
    s = sub.add_parser("scan"); s.add_argument("--dir"); s.add_argument("--out"); s.add_argument("--force", action="store_true")
    s.add_argument("--json", action="store_true")
    s.add_argument("--content")
    s = sub.add_parser("list"); s.add_argument("--out"); s.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    if a.cmd == "init":
        r = init(a.dir)
        print(json.dumps(r, ensure_ascii=False) if a.json else f"dossier de jeux : {r['games_dir']}")
    elif a.cmd == "scan":
        lib = scan(a.dir, a.out, a.force, a.content)
        if a.json:
            print(json.dumps(lib, indent=1, ensure_ascii=False))
        else:
            print_report(lib)
    else:
        lib = load_library(a.out)
        if not lib:
            print("aucun inventaire : lancer `game_library.py scan`", file=sys.stderr)
            return 1
        if a.json:
            print(json.dumps(lib, indent=1, ensure_ascii=False))
        else:
            print(f"{len(lib['games'])} jeu(x), scan du {lib['scanned_at']}")
            print_table(lib["games"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
