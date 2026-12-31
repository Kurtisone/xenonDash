#!/usr/bin/env python3
"""Suite de non-régression du banc (Dashboard Kinect 2.0.13604) : un parcours fixe, des captures comparées
à des références gardées hors du dépôt, des assertions sur le journal et la charge par fil, un verdict OK ou KO.

Une seule exécution de dash (tools/banc.py : Xvfb + lavapipe, rendu natif) sur une copie fraîche d'un instantané des
données. Les touches de menu partent une par une avec une pause : envoyées en rafale, une partie se perd pendant les
transitions (Escape x4 n'avait reculé que de deux niveaux).

Parcours (table PARCOURS ; « liste » les montre avec leurs références et les états gardés) :
  premiere      console neuve sans capteur : dash.firstuse jusqu'au bout, relance, hub ; garde l'état « configuree »
  menus         Welcome, My Xbox, Game/Video Library, Console Settings, Screen Resolution, Guide, Sign In
  squelette     capteur rejoué (work/kinect/rec6) : joueur suivi, coucou -> Kinect Hub
Assertions : dash vivant à la fin ; aucun « *** STOP » (KeBugCheck, fatal) ; aucune ligne « [fibre] » ; présence de
« [vd] découverte de l'affichage » ; Guide fermé et 15 s de repos, aucun fil (hors llvmpipe) au-dessus de 60 % d'un
cœur sur 10 s (régression des fibres de XAM : un fil à 99 %).

Sous-commandes :
  essai <nom> [--etat E] [--capteur rec6]    dash prêt pour un essai à la main ; puis joue <nom> <mots>, fin <nom>
  joue  <nom> <mot>...          touches, pauses (~8), captures (@nom), attentes (?motif@s) en un appel ; planche
  donnees <etat> <dossier>      dossier de données prêt (base, neuve, état gardé)
  shaders [--force]             régénère les shaders de l'instantané s'ils sont périmés
  init  [--data D] [--games G]  instantané des données de départ : copie de D (dossier de l'AppImage par défaut) sans
                                dash.log, dans <refs>/donnees ; liens vers les jeux présents dans G (~/XenonDash/Games)
                                dans <refs>/jeux (la Game Library de la suite ne change pas quand un jeu est ajouté) et
                                bibliothèque scannée sur ces liens dans <refs>/bibliotheque (copiée à chaque exécution)
  run   [parcours] [--etat E] [--name N] [--build B] [--display N] [--boot S] [--env K=V ...] [--only a,b]
                                exécute la suite ; code de sortie 0 = OK, 1 = KO, 2 = erreur. --env passe une variable à
                                dash (ex. DASH_XAM_FIBER_FIX=0 pour vérifier que la suite voit la régression des fibres)
  refs  <exécution> [--calib <exécution2>]   les captures de <exécution> deviennent les références (les regarder
                                avant !) ; avec --calib, tolérances par point d'après l'écart entre deux exécutions
                                correctes (3 fois l'écart mesuré, avec un plancher)

Références et instantané : <copie principale>/work/banc/refs/2.0.13604.0 (ou XD_BANC_REFS), hors du dépôt : ils
contiennent des images et des données du Dashboard. Exécutions : dossier de tools/banc.py (XD_BANC_RUNS).
"""
import argparse
import contextlib
import dataclasses
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import banc  # noqa: E402
import framecmp  # noqa: E402
import processus  # noqa: E402

VARIANT = "2.0.13604.0"
DEFAULT_DATA = os.path.expanduser(f"~/.local/share/xenondash/{VARIANT}")

# Langage des parcours, un mot par action :
#   Up, Return, g...   touche (PAUSE s après) ; « Right*5 » : en rafale (les flèches du ruban de tuiles la supportent ;
#                      Return, Escape et g partent seuls)
#   ~8                 pause de 8 s (remplace la pause par défaut de la touche précédente)
#   @nom               capture, comparée à la référence « nom »
#   ?motif@120         attend (120 s au plus) une ligne du journal qui contient le motif (expression régulière, sans espace)
PAUSE = 3


@dataclasses.dataclass
class Parcours:
    mots: str
    etat: str = "base"              # état de départ (voir « etat ») ; base = instantané « donnees », neuve = console neuve
    env: tuple = ()
    garde: str = ""                 # nom sous lequel garder les données si le verdict est OK
    exige: tuple = ()               # (motif, sens) qui doivent être dans le journal, en plus de LOG_REQUIRED
    suivi_min: int = 0              # part minimale (%) d'appels avec joueur suivi (ligne « [nui] cadence »), 0 = non jugé
    tolere: tuple = ()              # lignes [error] admises pour ce parcours
    besoin: str = ""                # dossier requis sous <copie principale>/work (enregistrement du capteur)


MENUS = """
@xmb Up @myxbox
Right*2 Return ~8 @gamelib Escape ~5 @gamelib_back
Right Return ~8 @videolib
Escape ~5 Right*5 Return ~5 Return ~5 @settings
Return ~5 Return ~5 @resolutions
Escape Escape Escape Escape ~4 g ~6 @guide Down ~2 Return ~8 @signin Return ~12 @signed_in
Escape ~15
"""  # fin : fermeture du Guide puis repos, la charge se mesure hors du travail passager de la connexion

# Écran hôte simulé (la liste des résolutions suit l'écran réel : DASH_VIDEO_MODES la fige pour la référence `resolutions`).
MODES_PC = "640x480,848x480,1024x768,1280x720,1280x768,1280x1024,1360x768,1440x900,1680x1050,1920x1080"
LOG_AFFICHAGE = (r"\[vd\] découverte de l'affichage", "découverte de l'affichage (liste des résolutions)")

# Première mise en route d'une console neuve, sans capteur (dash.firstuse, branche manette) : 11 pages à la touche A, puis
# XAM relance le Dashboard, qui arrive sur le hub.
PREMIERE = """
?dash\\.firstuse\\.xex@60 @accueil
Return ~6 @sommaire Return ~6 @tableau Return ~6 Return ~6 Return ~6 Return ~6 @commandes
Return ~6 Return ~6 Return ~6 Return ~6 @guide_xbox Return ~6 @fin
Return ?relance.du.Dashboard@60 ~40 @hub
"""

# Capteur rejoué (rec6, une image toutes les 133 ms : le coucou est reconnu dès le premier passage) : le joueur est
# suivi et son geste ouvre le Kinect Hub. Départ « base » : avec capteur, l'état « configuree » (manette) relancerait
# dash.firstuse (bits nui/vui absents).
SQUELETTE = r"""
?XdfLoadXexFromCache\("dash\.nuihub@200 ~8 @hub
"""
# Constatée à chaque rejeu au chargement de dashnui ; cause non cherchée.
STFS_DASHNUI = r"STFS read 1 file table blocks, but STFS headers expected 0"

PARCOURS = {
    # « premiere » d'abord : il produit l'état « configuree » (--tout suit l'ordre de cette table)
    "premiere": Parcours(PREMIERE, etat="neuve", env=("DASH_FIRSTUSE=1", "DASH_KINECT=0"), garde="configuree"),
    "menus": Parcours(MENUS, env=("DASH_KINECT=0", "DASH_VIDEO_MODES=" + MODES_PC), exige=(LOG_AFFICHAGE,)),  # sans capteur : le vrai Kinect branché changerait les écrans
    "squelette": Parcours(SQUELETTE, env=("DASH_KINECT_REPLAY={work}/kinect/rec6", "DASH_KINECT_REPLAY_MS=133"),
                          suivi_min=90, tolere=(STFS_DASHNUI,), besoin="kinect/rec6"),
}
# Tolérances par défaut (sans calibration) : écart moyen global (0-255), part des pixels à écart > 32, écart moyen de
# la pire zone (grille 8x6). Le rendu (lavapipe) est presque déterministe : entre deux exécutions, seuls diffèrent
# l'horloge du Guide et le logo Xbox animé (tous deux masqués) et la pulsation de l'élément choisi (écart faible, aucun
# pixel > 32). Le pointeur de la souris n'est plus dessiné (Xvfb -nocursor, tools/banc.py) : il apparaissait ou non au
# centre de l'écran selon l'instant. Planchers serrés pour qu'un texte changé (3 glyphes : ~110 pixels > 32, zone ~1,2)
# soit vu.
DEFAULT_TOL = {"ecart_moyen": 1.0, "part_gt32": 0.0005, "zone_max": 3.0}
FLOOR_TOL = {"ecart_moyen": 0.3, "part_gt32": 0.0001, "zone_max": 1.0}
# Zones ignorées (x, y, largeur, hauteur) : l'horloge du Guide (« 5:18 PM », pixels 845-868 x 176-193 changeants) et le
# logo Xbox animé en bas à droite (pixels 1127-1168 x 610-651 changeants, écart jusqu'à 30), présent sur tous les écrans.
CLOCK = (815, 172, 100, 26)
LOGO = (1118, 600, 60, 60)
MASKS = {cp: [LOGO, CLOCK] for cp in ("guide", "signin", "signed_in")}  # autres points : [LOGO]
AVATAR = (870, 295, 230, 370)  # présentateur de la première mise en route : avatar tiré au hasard à chaque lancement
MASKS.update({cp: [LOGO, AVATAR] for cp in ("accueil", "sommaire", "fin")})
MASKS["hub"] = [LOGO]
# Avec capteur rejoué, dépendent de l'instant de la capture : bandeau du bas (état de l'identification ou micro, image du
# capteur) et flèche de retour (main du joueur).
VARIABLES_CAPTEUR = [(660, 566, 545, 100), (90, 50, 75, 75)]
DEFAULT_GAMES = os.path.expanduser(os.environ.get("XENONDASH_GAMES_DIR", "~/XenonDash/Games"))

LOG_FORBIDDEN = [(r"\*\*\* STOP", "arrêt KeBugCheck"), (r"\[fibre\]", "avertissement des fibres de XAM")]
# Lignes [error] admises (expressions régulières). Toute autre ligne [error] du journal fait échouer la suite : une erreur
# est un défaut à corriger, ou un cas normal à journaliser plus bas, pas un bruit de fond. Liste vide depuis le 2026-11-26
# (150 lignes avant : périphériques absents sondés par XAM, modules optionnels absents, service Live hors ligne, appel
# indirect nul de l'Async Loader).
ERROR_ALLOWED = []
CPU_SECS = 10.0
CPU_MAX = 60.0


def main_checkout():
    root = banc.ROOT
    try:
        common = subprocess.run(["git", "-C", root, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                capture_output=True, text=True, check=True).stdout.strip()
        return os.path.dirname(common)
    except (OSError, subprocess.CalledProcessError):
        return root


def refs_dir():
    return os.environ.get("XD_BANC_REFS") or os.path.join(main_checkout(), "work/banc/refs", VARIANT)


def refs_de(nom):
    """Références d'un parcours : « menus » à la racine (dossier historique), les autres dans un sous-dossier."""
    return refs_dir() if nom == "menus" else os.path.join(refs_dir(), "parcours", nom)


def points(nom):
    return [m[1:] for m in PARCOURS[nom].mots.split() if m.startswith("@")]


def shaders_perimes(data, dossier="shaders"):
    """Parties dont les shaders d'un dossier de données n'ont pas la version du code (SHADER_VERSION) ou son shader_common.h."""
    with open(os.path.join(banc.ROOT, "tools/appimage/xenondash_import.py"), encoding="utf-8") as f:
        v = re.search(r'^SHADER_VERSION = "(\w+)"', f.read(), re.M).group(1)
    with open(os.path.join(banc.ROOT, "ngpu_core/translator/XenosRecomp/shader_common.h"), "rb") as f:
        contrat = hashlib.sha256(f.read()).hexdigest()
    res = []
    for part in ("dash", "hud"):
        try:
            with open(os.path.join(data, dossier, f"{part}.stamp"), encoding="utf-8") as f:
                m = re.search(r"\|v(\w+)(?:\|(\w+))?", f.read())  # XEX|XenosRecomp|vN|shader_common.h[|autres XEX]
            eu = m.group(1) if m else "illisible"
            if m and eu == v and m.group(2) != contrat:
                eu = f"{v} avec un autre shader_common.h"
        except OSError:
            eu = "absent"
        if eu != v:
            res.append(f"{part} : version {eu}, code {v}")
    return res


PROPRE_A_UNE_CONSOLE = ("xconfig.toml", "profiles", "Content", "Cache", "dash.log", "shaders")


def copie(src, dest, **options):
    """Copie d'un dossier de données : liens et trous des fichiers gardés."""
    shutil.copytree(src, dest, symlinks=True, copy_function=banc.copie_creuse, **options)


def prepare_donnees(etat, dest):
    """Dossier de données d'une exécution : « base » = l'instantané, « neuve » = l'instantané sans réglages ni profils
    (console sortie de sa boîte), autre nom = instantané neuf + ce que l'état gardé ajoute. Shaders : ceux de base, sauf d'une
    autre version que le code (shaders_du_code)."""
    snap = os.path.join(refs_dir(), "donnees")
    if not os.path.isdir(snap):
        sys.exit(f"pas d'instantané des données ({snap}) : banc_suite.py init")
    if os.path.exists(dest):
        shutil.rmtree(dest)
    ignore = None
    if etat != "base":
        ignore = lambda d, noms: [n for n in noms if d == snap and n in PROPRE_A_UNE_CONSOLE and n != "shaders"]
    copie(snap, dest, ignore=ignore)
    if etat not in ("base", "neuve"):
        src = os.path.join(refs_dir(), "etats", etat)
        if not os.path.isdir(src):
            sys.exit(f"état absent : {etat} ({src}) : lancer le parcours qui le produit (banc_suite.py liste)")
        copie(src, dest, dirs_exist_ok=True)
    shaders_du_code(dest)


def outils_de_shaders():
    """Copie dont XenosRecomp et xexinfo sont construits : celle-ci d'abord (traducteur du code essayé), sinon la principale."""
    for base in (banc.ROOT, main_checkout()):
        if all(os.path.isfile(os.path.join(base, x)) for x in ("ngpu_core/translator/build/XenosRecomp/XenosRecomp", "tools/xexinfo/build/xexinfo")):
            return base
    return None


def traduit(data, option, journal):
    """Traduit les shaders d'un dossier de données ; vrai si leur version est ensuite celle du code."""
    base = outils_de_shaders()
    if not base:
        return False
    env = dict(os.environ, PYTHONPATH=os.path.join(base, "tools"), PYTHONDONTWRITEBYTECODE="1")
    os.makedirs(os.path.dirname(journal), exist_ok=True)
    with open(journal, "w") as f:
        r = subprocess.run([sys.executable, os.path.join(base, "tools/appimage/xenondash_import.py"), data, option],
                           env=env, stdout=f, stderr=subprocess.STDOUT, timeout=1800)
    return not r.returncode and not shaders_perimes(data)


def shaders_du_code(data):
    """Un dossier de données aux shaders d'une autre version que le code reçoit ceux du code, gardés dans out/ de cette copie :
    l'instantané, commun à toutes les sessions, ne change pas (une autre branche y a peut-être sa version)."""
    if not shaders_perimes(data):
        return
    garde = os.path.join(banc.ROOT, "out", "banc-shaders")
    ici = os.path.join(data, "shaders")
    if os.path.isdir(garde) and not shaders_perimes(os.path.dirname(garde), "banc-shaders"):
        shutil.rmtree(ici, ignore_errors=True)
        copie(garde, ici)
    journal = os.path.join(banc.ROOT, "out", "xd", "banc-shaders.log")
    if not traduit(data, "--native-shaders", journal):    # ne retraduit que ce qui a changé (XEX, XenosRecomp, version)
        print(f"shaders de l'instantané d'une autre version que le code, et non retraduits : {journal}")
        return
    neuf = garde + ".neuf"
    shutil.rmtree(neuf, ignore_errors=True)
    copie(ici, neuf)
    shutil.rmtree(garde, ignore_errors=True)
    os.rename(neuf, garde)


def garde_etat(data, nom):
    """Garde les réglages, profils et contenus d'un dossier de données sous <refs>/etats/<nom>."""
    dst = os.path.join(refs_dir(), "etats", nom)
    neuf = dst + ".neuf"    # l'état précédent n'est remplacé qu'une fois la copie complète
    shutil.rmtree(neuf, ignore_errors=True)
    os.makedirs(neuf)
    for e in ("xconfig.toml", "profiles", "Content"):
        s = os.path.join(data, e)
        if os.path.isdir(s):
            copie(s, os.path.join(neuf, e))
        elif os.path.exists(s):
            shutil.copy2(s, neuf)
    if os.path.exists(dst):
        shutil.rmtree(dst)
    os.rename(neuf, dst)
    print(f"état « {nom} » gardé : {dst}")


def load_tol(nom="menus"):
    p = os.path.join(refs_de(nom), "tolerances.json")
    if os.path.exists(p):
        with open(p) as f:
            return json.load(f)
    return {}


def cmd_init(a):
    src = os.path.abspath(a.data)
    dst = os.path.join(refs_dir(), "donnees")
    if not os.path.isdir(src):
        sys.exit(f"absent : {src}")
    if os.path.exists(dst):
        shutil.rmtree(dst)
    copie(src, dst, ignore=shutil.ignore_patterns("dash.log", "dash.log.*"))
    print(f"instantané : {src} -> {dst}")
    # Jeux : liens vers les entrées présentes aujourd'hui (pas de copie : plusieurs Go). Un jeu ajouté plus tard ne
    # change pas la Game Library de la suite.
    games = os.path.abspath(a.games)
    gdst = os.path.join(refs_dir(), "jeux")
    if os.path.exists(gdst):
        shutil.rmtree(gdst)
    os.makedirs(gdst)
    if os.path.isdir(games):
        for e in sorted(os.listdir(games)):
            os.symlink(os.path.join(games, e), os.path.join(gdst, e))
    print(f"jeux : {len(os.listdir(gdst))} entrée(s) de {games} -> {gdst}")
    # Bibliothèque scannée sur ces liens : banc.py en donne une copie à chaque exécution, dont le scan du démarrage reste
    # incrémental (mêmes chemins) ; celle de l'utilisateur n'est jamais écrite.
    lib = os.path.join(refs_dir(), "bibliotheque")
    if os.path.exists(lib):
        shutil.rmtree(lib)
    subprocess.run([sys.executable, "-I", os.path.join(banc.ROOT, "tools/game_library.py"), "scan", "--out", lib],
                   env=dict(os.environ, XENONDASH_GAMES_DIR=gdst), check=True, stdout=subprocess.DEVNULL, timeout=600)
    print(f"bibliothèque : {lib}")


def masked(img, rects):
    if not rects:
        return img
    w, h, d = img
    b = bytearray(d)
    for x, y, rw, rh in rects:
        for yy in range(y, min(h, y + rh)):
            b[(yy * w + x) * 3:(yy * w + min(w, x + rw)) * 3] = bytes((min(w, x + rw) - x) * 3)
    return w, h, bytes(b)


def compare_masked(cp, ref, cur, nom="menus"):
    m = MASKS.get(cp, [LOGO]) + (VARIABLES_CAPTEUR if nom == "squelette" else [])
    return framecmp.compare(masked(framecmp.load(ref), m), masked(framecmp.load(cur), m))


def send(st, keys):
    """Envoie des touches ; rend le message d'erreur de xkeys.py (touche inconnue, fenêtre absente), vide si tout est parti."""
    env = banc.display_env(st)
    env["XKEYS_HOLD"] = env.get("XKEYS_HOLD", "0.12")
    r = subprocess.run([sys.executable, "-I", os.path.join(banc.ROOT, "tools/xkeys.py")] + keys, env=env, timeout=120,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    return (r.stderr.strip().splitlines() or [f"code {r.returncode}"])[-1] if r.returncode else ""


def scan_log(st):
    text = ""
    for p in (st["log"], st["out"]):
        try:
            with open(p, "rb") as f:
                text += f.read().decode("utf-8", "replace")
        except OSError:
            pass
    return text


def thread_loads(pid):
    """Charge par fil (% d'un cœur sur CPU_SECS), fils llvmpipe exclus, les plus chargés d'abord."""
    hz = os.sysconf("SC_CLK_TCK")
    t0 = banc.thread_ticks(pid)
    time.sleep(CPU_SECS)
    t1 = banc.thread_ticks(pid)
    rows = []
    for tid, (comm, ticks) in t1.items():
        if comm.startswith("llvmpipe"):
            continue
        rows.append((round(100.0 * (ticks - t0.get(tid, (comm, ticks))[1]) / hz / CPU_SECS, 1), comm))
    return sorted(rows, reverse=True) or [(0.0, "")]


def ecarts(cp, ref, cur, tol, parcours="menus"):
    """Compare une capture à sa référence (zones de MASKS ignorées) ; rend (mesures, pire zone, image des écarts, dépassements)."""
    r, diff = compare_masked(cp, ref, cur, parcours)
    zmax = max(z["ecart_moyen"] for z in r["zones"])
    t = dict(DEFAULT_TOL)
    t.update(tol.get(cp, {}))
    fails = []
    if r["ecart_moyen"] > t["ecart_moyen"]:
        fails.append(f"écart moyen {r['ecart_moyen']:.2f} > {t['ecart_moyen']:.2f}")
    if r["part_pixels_gt32"] > t["part_gt32"]:
        fails.append(f"pixels > 32 : {100 * r['part_pixels_gt32']:.2f} % > {100 * t['part_gt32']:.2f} %")
    if zmax > t["zone_max"]:
        fails.append(f"pire zone {zmax:.1f} > {t['zone_max']:.1f}")
    return r, zmax, diff, fails


def judge(cp, ref, cur, tol, outdir, name, parcours="menus"):
    """Verdict d'un point ; écrit l'image des écarts s'il échoue."""
    r, zmax, diff, fails = ecarts(cp, ref, cur, tol, parcours)
    if fails:
        w, h, d = diff
        dp = os.path.join(outdir, f"{name}_{cp}_ecarts.png")
        framecmp.write_png(dp, w, h, d)
        framecmp.montage([ref, cur, dp], os.path.join(outdir, f"{name}_{cp}_ref-capture-ecarts.png"), scale=2, cols=3)
    return {"point": cp, "ecart_moyen": r["ecart_moyen"], "part_gt32": r["part_pixels_gt32"], "zone_max": round(zmax, 2),
            "echecs": fails}


def vivant(st):
    """dash, ou le processus qui l'a remplacé (relance du Dashboard à la fin de dash.firstuse, titre natif)."""
    if banc.alive(st["dash_pid"]):
        return st["dash_pid"]
    enfants = [p for p in banc.relaunched_pids(st) if banc.is_ours(p, st["dir"])]
    for p in enfants:
        try:
            if os.path.basename(os.readlink(f"/proc/{p}/exe")) == "dash":
                return p
        except OSError:
            pass
    return 0


# Captures de plus d'un point qui diffère : la pulsation de l'élément choisi passe, un vrai défaut reste sur toutes. Sa période vaut 10
# captures, dont 6 de suite au-dessus du seuil (écran « settings », pire zone 0,25 à 2,65, mesuré le 29/12) : 4 reprises échouaient parfois.
REPRISES = 10


def joue(st, mots, conforme=None):
    """Exécute les mots d'un parcours ; rend {point: capture} et la liste des attentes manquées. conforme(point, capture) : faux
    = capture à reprendre."""
    shots, manques = {}, []
    mots = mots.split()
    for i, m in enumerate(mots):
        if not vivant(st):
            time.sleep(10)  # relance du Dashboard en cours
            if not vivant(st):
                manques.append(f"dash arrêté avant « {m} »")
                break
        suivant = mots[i + 1] if i + 1 < len(mots) else ""
        if m.startswith("@"):
            for _ in range(1 + REPRISES):
                with contextlib.redirect_stdout(io.StringIO()):
                    out = banc.capture(st, m[1:])
                if not (out and conforme) or conforme(m[1:], out):
                    break
                time.sleep(0.3)
            if out:
                shots[m[1:]] = out
        elif m.startswith("~"):
            time.sleep(float(m[1:]))
        elif m.startswith("?"):
            motif, _, delai = m[1:].rpartition("@")
            fin = time.time() + float(delai)
            while not re.search(motif, scan_log(st)):
                if time.time() > fin or not vivant(st):
                    manques.append(f"journal : « {motif} » absent après {delai} s")
                    return shots, manques
                time.sleep(2)
        else:
            touche, _, n = m.partition("*")
            rate = send(st, [touche] * int(n or 1))
            if rate:
                manques.append(f"touche « {m} » non envoyée : {rate}")
            if not suivant.startswith("~"):
                time.sleep(PAUSE)
    return shots, manques


def work_dir():
    return os.path.join(main_checkout(), "work")


def seul():
    """Un seul Dashboard à la fois : 2 Go d'arène chacun, mesures de charge faussées. Refuse s'il est de cette copie (appelé avant
    de toucher aux dossiers de données : l'un d'eux est peut-être le sien), attend s'il est à une autre session."""
    raison = processus.attend_libre(banc.dash_en_cours, float(os.environ.get("XD_ATTENTE_DASH", 900)))
    if raison:
        sys.exit(raison)


def lance(nom, data, build, display, env, boot):
    """Démarre dash (banc.py) avec les jeux et la bibliothèque figés des références."""
    seul()
    rd = refs_dir()
    if os.path.isdir(os.path.join(rd, "jeux")):
        env = [f"XENONDASH_GAMES_DIR={os.path.join(rd, 'jeux')}"] + env
    lib = os.path.join(rd, "bibliotheque")
    banc.cmd_start(argparse.Namespace(name=nom, data=data, build=build, display=display, env=env, arg=[], boot=boot,
                                      library=lib if os.path.isdir(lib) else None))


def cmd_essai(a):
    """Lance un dash pour un essai à la main : état choisi, capteur rejoué au besoin ; suite avec « joue » puis « fin »."""
    seul()
    data = os.path.join(banc.DEFAULT_RUNS, f"{a.nom}.donnees")
    os.makedirs(banc.DEFAULT_RUNS, exist_ok=True)
    prepare_donnees(a.etat, data)
    env = list(a.env)
    if a.capteur:
        env += [f"DASH_KINECT_REPLAY={os.path.join(work_dir(), 'kinect', a.capteur)}", "DASH_KINECT_REPLAY_MS=133"]
    elif not any(e.startswith("DASH_KINECT=") for e in env):
        env.append("DASH_KINECT=0")
    lance(a.nom, data, a.build, a.display, env, a.boot)
    return 0


def cmd_fin(a):
    banc.cmd_stop(argparse.Namespace(name=a.nom))
    shutil.rmtree(os.path.join(banc.DEFAULT_RUNS, f"{a.nom}.donnees"), ignore_errors=True)
    return 0


def cmd_run(a):
    nom = a.parcours
    p = PARCOURS[nom]
    if p.besoin and not os.path.isdir(os.path.join(work_dir(), p.besoin)):
        print(f"VERDICT {nom} : ABSENT (enregistrement {p.besoin} introuvable sous {work_dir()})")
        return 2
    seul()
    only = set(a.only.split(",")) if a.only else None
    data = os.path.join(banc.DEFAULT_RUNS, f"{a.name}.donnees")
    os.makedirs(banc.DEFAULT_RUNS, exist_ok=True)
    prepare_donnees(a.etat or p.etat, data)
    perimes = shaders_perimes(data)
    env = list(a.env)
    for e in p.env:
        k, _, v = e.partition("=")
        if not any(x.startswith(k + "=") for x in env):
            env.append(f"{k}={v.replace('{work}', work_dir())}")
    t0 = time.time()
    lance(a.name, data, a.build, a.display, env, a.boot)
    st = banc.load_state(a.name)
    tol = load_tol(nom)

    def conforme(cp, capture):
        ref = os.path.join(refs_de(nom), f"{cp}.png")
        return not os.path.exists(ref) or not ecarts(cp, ref, capture, tol, nom)[3]
    shots, manques = joue(st, p.mots, conforme)
    pid = vivant(st)
    alive_end = bool(pid)
    loads = thread_loads(pid) if pid else [(0.0, "")]
    load = loads[0]
    banc.save_state(a.name, st)
    banc.cmd_stop(argparse.Namespace(name=a.name))

    problems = list(manques)
    if not alive_end:
        problems.append("dash ne tourne plus à la fin du parcours")
    problems += [f"shaders de l'instantané périmés ({x}) : banc_suite.py shaders" for x in perimes]
    text = scan_log(st)
    suivis = [float(x) for x in re.findall(r"joueur suivi (\d+) %", text)]
    if p.suivi_min and max(suivis, default=0) < p.suivi_min:
        problems.append(f"squelette : joueur suivi {max(suivis, default=0):.0f} % au mieux (< {p.suivi_min} %)")
    for rx, what in LOG_FORBIDDEN:
        hits = [ln for ln in text.splitlines() if re.search(rx, ln)]
        if hits:
            problems.append(f"journal : {len(hits)} ligne(s) « {what} », ex. {hits[0][:160]}")
    for rx, what in p.exige:
        if not re.search(rx, text):
            problems.append(f"journal : absent : {what}")
    if load[0] > CPU_MAX:
        problems.append(f"charge : fil {load[1]} à {load[0]:.0f} % d'un cœur (> {CPU_MAX:.0f} %)")
    errors = [ln for ln in text.splitlines() if "[error]" in ln]
    n_err = len(errors)
    unexpected = [ln for ln in errors if not any(re.search(rx, ln) for rx in ERROR_ALLOWED + list(p.tolere))]
    if unexpected:
        problems.append(f"journal : {len(unexpected)} ligne(s) [error] hors liste, ex. {unexpected[0][:160]}")

    rows = []
    for cp in points(nom):
        if only and cp not in only:
            continue
        ref = os.path.join(refs_de(nom), f"{cp}.png")
        if cp not in shots:
            rows.append({"point": cp, "echecs": ["pas de capture"]})
        elif not os.path.exists(ref):
            rows.append({"point": cp, "echecs": [f"pas de référence : regarder la planche puis banc_suite.py refs {a.name}"]})
        else:
            rows.append(judge(cp, ref, shots[cp], tol, st["dir"], a.name, nom))

    planche = None
    if shots:  # toutes les captures sur une image : une seule à regarder
        planche = os.path.join(st["dir"], f"{a.name}_planche.png")
        framecmp.montage(list(shots.values()), planche, scale=4, cols=3)
    ko = bool(problems) or any(r["echecs"] for r in rows)
    verdict = {"nom": a.name, "parcours": nom, "verdict": "KO" if ko else "OK", "points": rows, "problemes": problems,
               "charge": loads[:8], "lignes_error": n_err, "duree_s": round(time.time() - t0)}
    with open(os.path.join(st["dir"], "verdict.json"), "w") as f:
        json.dump(verdict, f, indent=1, ensure_ascii=False)
    # Résumé court : seuls les échecs sont détaillés.
    bons = sum(not r["echecs"] for r in rows)
    print(f"\n{nom} : {bons}/{len(rows)} points, {time.time() - t0:.0f} s, lignes [error] : {n_err}")
    for r in rows:
        if r["echecs"]:
            print(f"  KO  {r['point']:<13} {'; '.join(r['echecs'])}")
    for x in problems:
        print(f"  KO  {x}")
    if planche:
        print(f"  planche ({', '.join(shots)}) : {planche}")
    print(f"VERDICT {nom} : {verdict['verdict']}")
    if p.garde and not problems:  # les références absentes d'un premier passage n'empêchent pas de garder l'état
        garde_etat(data, p.garde)
    shutil.rmtree(data, ignore_errors=True)
    return 1 if ko else 0


def cmd_refs(a):
    src = banc.run_dir(a.run)
    with open(os.path.join(src, "verdict.json"), encoding="utf-8") as f:
        nom = json.load(f)["parcours"]
    rd = refs_de(nom)
    os.makedirs(rd, exist_ok=True)
    CHECKPOINTS = points(nom)
    missing = [cp for cp in CHECKPOINTS if not os.path.exists(os.path.join(src, f"{a.run}_{cp}.png"))]
    if missing:
        sys.exit(f"captures absentes dans {src} : {', '.join(missing)}")
    for cp in CHECKPOINTS:
        shutil.copyfile(os.path.join(src, f"{a.run}_{cp}.png"), os.path.join(rd, f"{cp}.png"))
    print(f"{len(CHECKPOINTS)} références : {rd}")
    if not a.calib:
        return 0
    other = banc.run_dir(a.calib)
    tol = {}
    for cp in CHECKPOINTS:
        r, _ = compare_masked(cp, os.path.join(src, f"{a.run}_{cp}.png"), os.path.join(other, f"{a.calib}_{cp}.png"), nom)
        zmax = max(z["ecart_moyen"] for z in r["zones"])
        tol[cp] = {"ecart_moyen": round(max(FLOOR_TOL["ecart_moyen"], 3 * r["ecart_moyen"]), 2),
                   "part_gt32": round(max(FLOOR_TOL["part_gt32"], 3 * r["part_pixels_gt32"]), 4),
                   "zone_max": round(max(FLOOR_TOL["zone_max"], 3 * zmax), 1)}
        print(f"  {cp:<13} écart entre exécutions {r['ecart_moyen']:5.2f}, >32 {100 * r['part_pixels_gt32']:5.2f} %, "
              f"pire zone {zmax:5.1f} -> tolérance {tol[cp]}")
    with open(os.path.join(rd, "tolerances.json"), "w") as f:
        json.dump(tol, f, indent=1)
    print(f"tolérances : {os.path.join(rd, 'tolerances.json')}")
    return 0


def cmd_shaders(a):
    """Régénère les shaders de l'instantané (sur une copie ; l'ancien jeu reste dans shaders.precedent)."""
    rd = refs_dir()
    snap = os.path.join(rd, "donnees")
    if not a.force and not shaders_perimes(snap):
        print("shaders de l'instantané à jour")
        return 0
    tmp = os.path.join(rd, "donnees.regen")
    shutil.rmtree(tmp, ignore_errors=True)
    copie(snap, tmp)
    log = os.path.join(rd, "shaders.log")
    if not traduit(tmp, "--regen-shaders", log):
        print(f"échec : {log}")
        shutil.rmtree(tmp, ignore_errors=True)
        return 1
    ancien = os.path.join(rd, "shaders.precedent")
    shutil.rmtree(ancien, ignore_errors=True)
    os.rename(os.path.join(snap, "shaders"), ancien)
    os.rename(os.path.join(tmp, "shaders"), os.path.join(snap, "shaders"))
    shutil.rmtree(tmp)
    print(f"shaders régénérés ; précédents : {ancien} ; journal : {log}")
    return 0


def cmd_liste(a):
    for nom, p in PARCOURS.items():
        refs = sum(os.path.exists(os.path.join(refs_de(nom), f"{c}.png")) for c in points(nom))
        print(f"{nom:<16} départ {p.etat:<14} {len(points(nom))} points, {refs} références"
              + (f", garde « {p.garde} »" if p.garde else ""))
    d = os.path.join(refs_dir(), "etats")
    print("états gardés : " + (", ".join(sorted(os.listdir(d))) if os.path.isdir(d) else "aucun"))
    return 0


def cmd_donnees(a):
    """Dossier de données prêt à l'emploi pour un essai à la main (banc.py start <nom> --data <dossier>)."""
    prepare_donnees(a.etat, os.path.abspath(a.dest))
    print(os.path.abspath(a.dest))
    return 0


def cmd_joue(a):
    """Joue des mots de parcours sur un dash lancé par banc.py start (un seul appel au lieu d'un par touche)."""
    st = banc.load_state(a.nom)
    shots, manques = joue(st, " ".join(a.mots))
    banc.save_state(a.nom, st)
    if len(shots) > 1:
        planche = os.path.join(st["dir"], f"{a.nom}_planche.png")
        framecmp.montage(list(shots.values()), planche, scale=4, cols=3)
        print(f"planche : {planche}")
    for m in manques:
        print(f"KO  {m}")
    return 1 if manques else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("init")
    p.add_argument("--data", default=DEFAULT_DATA)
    p.add_argument("--games", default=DEFAULT_GAMES)
    p.set_defaults(fn=cmd_init)
    p = sp.add_parser("run")
    p.add_argument("parcours", nargs="?", default="menus", choices=list(PARCOURS))
    p.add_argument("--etat", help="état de départ (défaut : celui du parcours)")
    p.add_argument("--name", help="nom de l'exécution (défaut : celui du parcours)")
    p.add_argument("--build", default=banc.DEFAULT_BUILD)
    p.add_argument("--display", type=int, default=95)
    p.add_argument("--boot", type=int, default=75)
    p.add_argument("--env", action="append", default=[])
    p.add_argument("--only")
    p.set_defaults(fn=cmd_run)
    p = sp.add_parser("refs")
    p.add_argument("run")
    p.add_argument("--calib")
    p.set_defaults(fn=cmd_refs)
    p = sp.add_parser("shaders")
    p.add_argument("--force", action="store_true")
    p.set_defaults(fn=cmd_shaders)
    sp.add_parser("liste").set_defaults(fn=cmd_liste)
    p = sp.add_parser("donnees")
    p.add_argument("etat")
    p.add_argument("dest")
    p.set_defaults(fn=cmd_donnees)
    p = sp.add_parser("essai")
    p.add_argument("nom")
    p.add_argument("--etat", default="base", help="base, neuve ou un état gardé")
    p.add_argument("--capteur", help="enregistrement rejoué (rec6...)")
    p.add_argument("--env", action="append", default=[])
    p.add_argument("--build", default=banc.DEFAULT_BUILD)
    p.add_argument("--display", type=int, default=96)
    p.add_argument("--boot", type=int, default=75)
    p.set_defaults(fn=cmd_essai)
    p = sp.add_parser("fin")
    p.add_argument("nom")
    p.set_defaults(fn=cmd_fin)
    p = sp.add_parser("joue")
    p.add_argument("nom")
    p.add_argument("mots", nargs="+")
    p.set_defaults(fn=cmd_joue)
    a = ap.parse_args()
    if a.fn is cmd_run:
        a.name = a.name or a.parcours
    sys.exit(a.fn(a) or 0)


if __name__ == "__main__":
    main()
