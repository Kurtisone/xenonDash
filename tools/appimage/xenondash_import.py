#!/usr/bin/env python3
"""Import au premier lancement de l'AppImage : mise à jour officielle -> game_data_root.

Réutilise les étapes `extract` et `assets` de tools/port_dashboard.py (copié dans l'AppImage avec
tools/stfs.py, xex_resource.py, xzp_alias.py, xex_rekey.py, dash_shaders.py, hud_shaders.py et l'outil xexinfo).
Python 3 système requis.

Avec --native-shaders (AppImage native, 13604), génère aussi les shaders SPIR-V du rendu natif, à partir des
fichiers importés et des outils de l'AppImage (XenosRecomp et dxc : XD_XENOSRECOMP, xxhsum : XD_XXHSUM, définis par AppRun) :
  <root>/shaders/dash  <- dash.xex (conteneurs 0x102A11xx)
  <root>/shaders/avatar <- SystemExtPartition/20352400/AvatarEditor.xex (éditeur d'avatar, 2e exécutable ; absent : ignoré)
  <root>/shaders/biometric <- SystemExtPartition/20352400/BiometricSetup.xex (Kinect ID, 3e exécutable ; absent : ignoré)
  <root>/shaders/hud   <- xam.xex de la mise à jour, copié à l'import (conteneurs 0x102A0E0x du HUD ; rechiffré si besoin)
Idempotent : <part>.stamp décrit les entrées (empreintes du XEX, de XenosRecomp, version du format) ; une génération n'est
refaite que si elles changent. Un échec est signalé (ligne « ÉCHEC ») sans interrompre l'import ; les shaders non traduits
sont listés dans <root>/shaders/<part>-echecs.txt.

usage: xenondash_import.py <game_data_root> <mise_à_jour> [--modules <dossier XeBuilds>]
                           [--shrdres-xam <xam.xex complet>] [--games-example <games.example.toml>] [--native-shaders]
                           [--system-ext <dossier>]
       xenondash_import.py <game_data_root> <mise_à_jour> --system-ext-only   partition système étendue seule
       xenondash_import.py <game_data_root> --native-shaders   génération seule, si nécessaire
       xenondash_import.py <game_data_root> --regen-shaders    génération seule, forcée
"""
import argparse
import hashlib
import os
import re
import shutil
import sys
import tempfile
import types

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import port_dashboard as pd  # noqa: E402  (ROOT = dossier parent de tools/)
import dash_shaders as ds  # noqa: E402
import hud_shaders as hs  # noqa: E402

# À incrémenter si le format des shaders générés change (force une régénération chez les utilisateurs).
SHADER_VERSION = "19"
# VS traduits en mode NGPU : export mémoire (dash.xex), fond en coordonnées de fenêtre (BiometricSetup.xex).
DASH_NGPU_KEYS = {0xCE950F3EB8C7788D, 0x18D3D6C39B47C97A}


def say(msg):
    print(f"[shaders] {msg}", flush=True)


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for blk in iter(lambda: f.read(1 << 20), b""):
            h.update(blk)
    return h.hexdigest()


def check_xex(src, pd, pe, log_path):
    """xexinfo rend 0 même quand il ne décode rien : vérifier la marque XEX2 puis l'image PE produite, avec un message exploitable."""
    with open(src, "rb") as f:
        head = f.read(16)
    size = os.path.getsize(src)
    if head[:4] != b"XEX2":
        raise SystemExit(f"{os.path.basename(src)} n'est pas un XEX2 (taille {size}, début {head.hex()}) : mauvais fichier extrait de la mise à jour")
    pd.run([pd.XEXINFO, src, pe], log_path=log_path)
    with open(pe, "rb") as f:
        ok = f.read(2) == b"MZ"
    if not ok:
        tail = "\n".join(open(log_path, errors="replace").read().splitlines()[-5:])
        raise SystemExit(f"{os.path.basename(src)} : XEX2 (taille {size}) mais xexinfo n'a pas produit d'image PE (chiffrement/compression/delta non gérés ?)\n{tail}")


def part_stamp(xex, xenos_root, extra_xex=None, ngpu_from=None):
    """Empreinte des entrées d'une partie (contenu de <part>.stamp)."""
    xenos_bin = os.path.join(xenos_root, "build", "XenosRecomp", "XenosRecomp")
    contrat = os.path.join(xenos_root, "XenosRecomp", "shader_common.h")   # HLSL commun et contrat avec le rendu
    return "|".join([sha(xex), sha(xenos_bin), f"v{SHADER_VERSION}", sha(contrat)] + [sha(x) for x in (extra_xex or []) + (ngpu_from or [])])


def up_to_date(root, part, xex, xenos_root, extra_xex=None, ngpu_from=None):
    dest = os.path.join(root, "shaders", part)
    if not os.path.isfile(dest + ".stamp") or not os.path.isdir(dest):
        return False
    with open(dest + ".stamp") as f:
        return f.read().strip() == part_stamp(xex, xenos_root, extra_xex, ngpu_from)


def generate_part(root, part, xex, xenos_root, tmp, force, extra_xex=None, ngpu_from=None):
    """Génère <root>/shaders/<part> à partir de `xex` (dash.xex ou xam.xex) ; `extra_xex` : autres images dont les conteneurs
    s'ajoutent (dashnui.xex pour la partie dash : mêmes conteneurs 0x102A11xx, clés de microcode distinctes ; Guide.NuiTroubleshooter.xex pour hud) ;
    `ngpu_from` : images dont les shaders, présents aussi dans `xex`, sont traduits en mode NGPU. Lève pd.StageError."""
    dest = os.path.join(root, "shaders", part)
    stamp_path = dest + ".stamp"
    stamp = part_stamp(xex, xenos_root, extra_xex, ngpu_from)
    why = "régénération demandée" if force else None
    if not force and os.path.isfile(stamp_path) and os.path.isdir(dest):
        old = open(stamp_path).read().strip()
        if old == stamp:
            say(f"{part} : déjà généré ({len(os.listdir(dest))} fichiers)")
            return
        # Cause écrite dans le journal : une régénération à chaque lancement serait un défaut (le tampon est sur le disque des données).
        o, n = old.split("|"), stamp.split("|")
        names = ["XEX source", "XenosRecomp", "version du format", "shader_common.h"] + [os.path.basename(x) for x in (extra_xex or []) + (ngpu_from or [])]
        changed = [names[i] if i < len(names) else f"entrée {i}" for i in range(max(len(o), len(n)))
                   if i >= len(o) or i >= len(n) or o[i] != n[i]]
        why = "changé : " + ", ".join(changed)
    elif not force:
        why = "première génération" if not os.path.isfile(stamp_path) else "dossier absent"
    say(f"{part} : génération depuis {os.path.basename(xex)} ({why} ; XenosRecomp {xenos_root} ; cache {dest})")
    bins = os.path.join(tmp, f"{part}-bins")
    new = os.path.join(root, "shaders", f".new-{part}")
    shutil.rmtree(new, ignore_errors=True)
    if os.path.exists(stamp_path):
        os.remove(stamp_path)
    # Une génération coupée (AppImage fermée) reprend ses traductions, seulement si toutes ses entrées sont les mêmes.
    travail = ds.dossiers_travail(new)
    marque = os.path.join(travail[0], "tampon")
    if force or not (os.path.isfile(marque) and open(marque).read().strip() == stamp):
        for d in travail:
            shutil.rmtree(d, ignore_errors=True)
    os.makedirs(travail[0], exist_ok=True)
    with open(marque, "w") as f:
        f.write(stamp + "\n")
    if part in ("dash", "avatar", "biometric"):  # mêmes conteneurs de shaders (D3D 2.0.20158 identique)
        src = xex
        pe = os.path.join(tmp, "dash.pe")
        check_xex(src, pd, pe, os.path.join(tmp, "dash_xexinfo.txt"))
        ds.extract(pe, bins)
        done, fails = ds.translate(bins, new, xenos_root, log=say)
        # VS de dash à export mémoire lus ensuite par dash : retraduits en mode NGPU (sinon export absent). CE950F3EB8C7788D : 3 passes
        # du cadre Kinect du menu (profondeur 128x96 de la scène). Les 64 VS à export du décodeur WMV (décodé en logiciel) restent hors liste.
        # biometric : le NUI est lié dans le titre, ses shaders (mêmes clés que ceux de dashnui.xex, 41/41) sont mêlés à ceux de l'interface.
        ngpu_keys = set(DASH_NGPU_KEYS)
        for i, nui in enumerate(ngpu_from or []):
            npe, nbins = os.path.join(tmp, f"nui{i}.pe"), os.path.join(tmp, f"{part}-nui{i}")
            pd.run([pd.XEXINFO, nui, npe], log_path=os.path.join(tmp, f"nui{i}_xexinfo.txt"))
            if ds.extract(npe, nbins):
                ngpu_keys |= {ds.microcode_key(open(os.path.join(nbins, n), "rb").read()) for n in os.listdir(nbins) if n.endswith(".bin")}
        ngpu_bins = os.path.join(tmp, f"{part}-ngpu")
        os.makedirs(ngpu_bins, exist_ok=True)
        for name in os.listdir(bins):
            if name.endswith(".bin") and ds.microcode_key(open(os.path.join(bins, name), "rb").read()) in ngpu_keys:
                shutil.copyfile(os.path.join(bins, name), os.path.join(ngpu_bins, name))
        if os.listdir(ngpu_bins):
            n, ngpu_fails = ds.translate(ngpu_bins, new, xenos_root, log=say, ngpu=True)
            fails = fails + ngpu_fails
        for i, extra in enumerate(extra_xex or []):  # dashnui.xex : shaders du suivi du squelette (GPU), même dossier de sortie
            epe = os.path.join(tmp, f"extra{i}.pe")
            pd.run([pd.XEXINFO, extra, epe], log_path=os.path.join(tmp, f"extra{i}_xexinfo.txt"))
            say(f"{part} : conteneurs de {os.path.basename(extra)}")
            ebins = os.path.join(tmp, f"{part}-extra{i}")
            if not ds.extract(epe, ebins):  # dash.nuihub.xex : aucun conteneur
                continue
            # XENOS_RECOMP_NGPU (export mémoire, sommets en coordonnées de fenêtre) : sans lui, aucun squelette suivi.
            n, extra_fails = ds.translate(ebins, new, xenos_root, log=say, ngpu=True)
            done, fails = done + n, fails + extra_fails
    else:
        src = os.path.join(tmp, "xam_rekey.xex")
        pd.run([sys.executable, os.path.join(pd.TOOLS, "xex_rekey.py"), xex, src])
        pe = os.path.join(tmp, "xam.pe")
        pd.run([pd.XEXINFO, src, pe], log_path=os.path.join(tmp, "xam_xexinfo.txt"))
        hs.extract(pe, bins)
        done, fails = hs.translate(bins, new, xenos_root)
        for i, extra in enumerate(extra_xex or []):  # Guide.NuiTroubleshooter.xex (Kinect Tuner) : ses propres conteneurs 0x102A0E0x
            epe = os.path.join(tmp, f"hextra{i}.pe")
            pd.run([pd.XEXINFO, extra, epe], log_path=os.path.join(tmp, f"hextra{i}_xexinfo.txt"))
            say(f"{part} : conteneurs de {os.path.basename(extra)}")
            ebins = os.path.join(tmp, f"{part}-extra{i}")
            hs.extract(epe, ebins)
            # XENOS_RECOMP_NGPU : l'image de profondeur du Tuner est dessinee en coordonnees de fenetre (PA_CL_VTE_CNTL = 0) ; sans
            # g_ScreenMul / g_ScreenAdd, ses sommets en pixels tombaient hors de l'ecran (rien dessine).
            n, extra_fails = hs.translate(ebins, new, xenos_root, ngpu=True)
            done, fails = done + n, fails + extra_fails
    if done == 0:
        raise pd.StageError("aucun shader traduit (voir ci-dessus)")
    with open(os.path.join(root, "shaders", f"{part}-echecs.txt"), "w") as f:
        for name, stage, cause in fails:
            f.write(f"{name}\t{stage}\t{cause}\n")
    shutil.rmtree(dest, ignore_errors=True)
    os.replace(new, dest)
    with open(stamp_path, "w") as f:
        f.write(stamp + "\n")
    for d in travail:
        shutil.rmtree(d, ignore_errors=True)
    say(f"{part} : {done} shaders dans {dest}, {len(fails)} non traduit(s) (liste : {part}-echecs.txt)")
    for name, stage, cause in fails[:5]:
        say(f"  non traduit : {name} ({stage}) {cause}")


def generate_native_shaders(root, force=False):
    """Génère les shaders de toutes les parties. Renvoie la liste des parties en échec (l'import continue malgré un échec)."""
    xenos = ds.xenos_root()
    miss = ds.xenos_missing(xenos)
    if miss:
        say(f"ÉCHEC : XenosRecomp incomplet sous {xenos} (manque : {', '.join(miss)}) : tools/build_xenosrecomp.sh ou XD_XENOSRECOMP")
        return ["dash", "hud"]
    if not os.environ.get("XD_XXHSUM") and not shutil.which("xxhsum"):
        say("ÉCHEC : xxhsum introuvable (XD_XXHSUM=<chemin>)")
        return ["dash", "hud"]
    failed, jobs = [], []
    ext = os.path.join(root, "SystemExtPartition", "20352400")
    for part, xex in (("dash", os.path.join(root, "dash.xex")), ("hud", os.path.join(root, "xam.xex")),
                      ("avatar", os.path.join(ext, "AvatarEditor.xex")), ("biometric", os.path.join(ext, "BiometricSetup.xex"))):
        if part == "avatar" and not os.path.isfile(xex):
            say("avatar : AvatarEditor.xex absent de la partition système étendue : shaders de l'éditeur non générés (Customize Avatar : MiniCreator)")
            continue
        if part == "biometric" and not os.path.isfile(xex):
            say("biometric : BiometricSetup.xex absent de la partition système étendue : shaders de Kinect ID non générés (tuile sans effet)")
            continue
        if not os.path.isfile(xex):
            say(f"{part} : {os.path.basename(xex)} absent de la mise à jour : shaders non générés")
            failed.append(part)
            continue
        extra = nui = None
        try:
            if part == "dash":
                # dashnui.xex (suivi du squelette : 41 shaders) et dash.nuihub.xex (Kinect Hub ; aucun conteneur de shader mesuré le 2026-11-29,
                # il dessine par la bibliothèque D3D de dash.xex) : leurs conteneurs 0x102A11xx s'ajoutent à ceux de dash.xex.
                # nuihud.xex (Guide Kinect) : aucun conteneur non plus, il dessine avec les shaders de XAM (partie hud).
                extra = [x for x in (os.path.join(root, "SystemExtPartition", "20352400", n) for n in ("dashnui.xex", "dash.nuihub.xex"))
                         if os.path.isfile(x)] or None
            elif part == "hud":
                # Guide.NuiTroubleshooter.xex (Kinect Tuner, XUI de XAM recompilé) : 9 conteneurs de shaders propres (mesuré le 2026-11-29),
                # d'ancien format comme ceux de xam.xex ; nuihud.xex n'en a aucun.
                tuner = os.path.join(root, "SystemExtPartition", "20352400", "Guide.NuiTroubleshooter.xex")
                extra = [tuner] if os.path.isfile(tuner) else None
            elif part == "biometric":
                nui = [x for x in (os.path.join(ext, "dashnui.xex"),) if os.path.isfile(x)] or None
            jobs.append((part, xex, extra, nui, not force and up_to_date(root, part, xex, xenos, extra, nui)))
        except OSError as e:
            say(f"ÉCHEC {part} : {e}")
            failed.append(part)
    # Lu par l'écran de lancement (tools/splash) pour estimer le temps restant.
    say("à générer : " + " ".join(job[0] for job in jobs if not job[4]))
    for part, xex, extra, nui, _ in jobs:
        os.makedirs(os.path.join(root, "shaders"), exist_ok=True)
        tmp = tempfile.mkdtemp(prefix=f"xenondash-{part}-")
        try:
            generate_part(root, part, xex, xenos, tmp, force, extra, nui)
        except (pd.StageError, OSError, RuntimeError) as e:
            say(f"ÉCHEC {part} : {e}")
            failed.append(part)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
            shutil.rmtree(os.path.join(root, "shaders", f".new-{part}"), ignore_errors=True)
    return failed


def build_system_ext(update, dst):
    """Reconstruit la partition système étendue de XAM à partir d'un dossier $SystemUpdate à plat (mise à jour dézippée).

    Disposition (relevée dans les accès de XAM et vérifiée à l'exécution : index des paquets rempli, création d'avatar) :
      system.manifest                            -> <dst>/system.manifest
      FFFE07DF0000000{1,2,6,8}                   -> <dst>/Content/0000000000000000/FFFE07DF/00008000/
      Xna_TitleLauncher.xex                      -> <dst>/32000100/
      autres .xex / .lex / .xzp, su20076000_*    -> <dst>/20352400/
    Construit dans <dst>.new puis remplace <dst> à la fin seulement : un échec laisse l'ancienne partition intacte.
    Renvoie le nombre de fichiers copiés (0 si system.manifest est absent : rien n'est touché).
    """
    manifest = os.path.join(update, "system.manifest")
    if not os.path.isfile(manifest):
        pd.log(f"ERREUR : pas de system.manifest dans {update} : partition système étendue non construite "
               "(index des paquets XAM vide : création d'avatar indisponible)")
        return 0
    new = dst + ".new"
    shutil.rmtree(new, ignore_errors=True)
    try:
        os.makedirs(new)
        shutil.copy2(manifest, os.path.join(new, "system.manifest"))
        n = 1
        for name in sorted(os.listdir(update)):
            src = os.path.join(update, name)
            if name == "system.manifest" or not os.path.isfile(src):
                continue
            if re.fullmatch(r"FFFE07DF0000000[1268]", name):
                sub = os.path.join("Content", "0000000000000000", "FFFE07DF", "00008000")
            elif name == "Xna_TitleLauncher.xex":
                sub = "32000100"
            elif name.lower().endswith((".xex", ".lex", ".xzp")) or name.startswith("su20076000_"):
                sub = "20352400"
            else:
                continue
            os.makedirs(os.path.join(new, sub), exist_ok=True)
            shutil.copy2(src, os.path.join(new, sub, name))
            n += 1
    except OSError:
        shutil.rmtree(new, ignore_errors=True)
        raise
    replace_dir(new, dst)
    return n


def replace_dir(new, dst):
    """Remplace dst par new ; l'ancien dst n'est supprimé qu'une fois new en place."""
    old = dst + ".old"
    shutil.rmtree(old, ignore_errors=True)
    if os.path.lexists(dst):
        os.replace(dst, old)
    os.replace(new, dst)
    shutil.rmtree(old, ignore_errors=True)


def system_ext_source(update):
    """Dossier d'où construire la partition : la mise à jour si c'est un dossier.

    Un paquet STFS su20076000_* ne contient pas system.manifest ni les modules de la partition (seulement les
    $flash_*, cf. tools/stfs.py) : l'extraire ne suffit pas. On prend alors le dossier qui le contient s'il porte
    system.manifest (paquet laissé dans son $SystemUpdate) ; sinon None (partition impossible à construire).
    """
    if os.path.isdir(update):
        return update
    parent = os.path.dirname(os.path.abspath(update))
    if os.path.isfile(os.path.join(parent, "system.manifest")):
        return parent
    return None


def import_system_ext(root, update, system_ext=None):
    """Installe <root>/SystemExtPartition : copie d'un dossier fourni (--system-ext), sinon construit depuis la mise à jour.

    XAM lit son index des paquets (Guide.AvatarMiniCreator.xex, etc.) dans system.manifest de cette partition ; sans elle,
    la création d'avatar est sautée après la connexion.
    """
    dst = os.path.join(root, "SystemExtPartition")
    if system_ext:
        if os.path.isdir(system_ext):
            new = dst + ".new"
            shutil.rmtree(new, ignore_errors=True)
            shutil.copytree(system_ext, new)
            replace_dir(new, dst)
            pd.log(f"partition système étendue copiée depuis {system_ext}")
            return
        pd.log(f"avertissement : --system-ext {system_ext} n'est pas un dossier : ignoré, construction depuis la mise à jour")
    if os.path.isdir(update) and os.path.isdir(os.path.join(update, "SystemExtPartition")):
        return import_system_ext(root, update, os.path.join(update, "SystemExtPartition"))
    src = system_ext_source(update)
    if src is None:
        pd.log(f"ERREUR : {update} est un paquet STFS (ou un fichier isolé) sans system.manifest à côté : partition "
               "système étendue non construite, création d'avatar indisponible. Importer le dossier $SystemUpdate "
               "complet (mise à jour dézippée) pour l'obtenir.")
        return
    n = build_system_ext(src, dst)
    if n:
        pd.log(f"partition système étendue construite depuis {src} : {n} fichiers dans {dst}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root", help="game_data_root à remplir (~/.local/share/xenondash/<version>)")
    ap.add_argument("update", nargs="?", help="dossier $SystemUpdate / mise à jour extraite, paquet STFS ou dash.xex")
    ap.add_argument("--modules", help="modules et polices complets de la version (archive XeBuilds)")
    ap.add_argument("--fonts-dir", help="dossier de polices XenonCLatin/XenonJKLatin/XenonSCLatin.xtt "
                                       "(sans les modules .xex d'une archive XeBuilds)")
    ap.add_argument("--shrdres-xam", help="xam.xex complet (mise à jour récente, ex. 17559) d'où tirer shrdres.xzp")
    ap.add_argument("--system-ext", help="partition système étendue (dossier avec system.manifest, 20352400/, 32000100/, "
                                         "Content/) ; par défaut <mise à jour>/SystemExtPartition si présent")
    ap.add_argument("--system-ext-only", action="store_true",
                    help="(re)construire seulement <root>/SystemExtPartition depuis la mise à jour (installations "
                         "importées avant la partition système étendue)")
    ap.add_argument("--games-example", help="modèle de games.toml")
    ap.add_argument("--native-shaders", action="store_true", help="générer les shaders SPIR-V du rendu natif (si nécessaire)")
    ap.add_argument("--regen-shaders", action="store_true", help="régénérer les shaders SPIR-V du rendu natif (sans import)")
    a = ap.parse_args()

    root = os.path.abspath(a.root)
    if a.regen_shaders or (a.native_shaders and not a.update):
        if not os.path.isfile(os.path.join(root, "dash.xex")):
            sys.exit("[shaders] dash.xex absent : importer d'abord la mise à jour (AppImage --import <mise à jour>)")
        failed = generate_native_shaders(root, force=a.regen_shaders)
        sys.exit(1 if failed else 0)
    if not a.update:
        ap.error("mise à jour requise (ou --native-shaders / --regen-shaders)")
    if a.system_ext_only:
        if not os.path.isfile(os.path.join(root, ".ready")):
            sys.exit("[import] --system-ext-only : données non importées sous " + root)
        import_system_ext(root, a.update, a.system_ext)
        sys.exit(0)

    os.makedirs(root, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="xenondash-import-")
    try:
        ns = types.SimpleNamespace(source=a.update, flash_dir=a.modules, fonts_dir=a.fonts_dir, shrdres=None,
                                   shrdres_xam=a.shrdres_xam)
        ctx = {"dest": os.path.join(tmp, "proj"), "work": os.path.join(tmp, "work")}
        os.makedirs(ctx["work"])
        for name, fn in (("extract", pd.stage_extract), ("assets", pd.stage_assets)):
            pd.log(f"=== {name} ===")
            fn(ns, ctx)
        src = os.path.join(ctx["dest"], "assets")
        stage = root + ".import"
        shutil.rmtree(stage, ignore_errors=True)
        shutil.copytree(src, stage)
        for d in ("dash.xex", "flash"):  # remplace seulement les fichiers importés (profils et games.toml conservés)
            dst = os.path.join(root, d)
            if os.path.isdir(dst):
                shutil.rmtree(dst)
            elif os.path.exists(dst):
                os.remove(dst)
            shutil.move(os.path.join(stage, d), dst)
        shutil.rmtree(stage, ignore_errors=True)
        # xam.xex de la mise à jour elle-même (même version que le Dashboard) : source des shaders du HUD.
        # La racine des données doit contenir la version REKEYÉE (clé retail), pas le brut : le chargeur
        # résout game:\xam.xex tantôt vers la flash (montage dash::xamrt), tantôt vers la racine (montage
        # « game: » du noyau = répertoire de l'exécutable ; la correspondance des préfixes du VFS est
        # insensible à la casse et l'ordre de la map arbitre — le brut, clé de session chiffrée XEX1,
        # échouait au déchiffrement retail/devkit : « XEX load failed with code 2 », Guide mort ;
        # mesure strace du 2026-11-21 : le loader ouvrait <racine>/xam.xex, pas flash/xam.xex).
        own_xam = next((f for f in ctx["files"] if os.path.basename(f).lower() == "$flash_xam.xex"), None)
        root_xam = os.path.join(root, "xam.xex")
        flash_xam = os.path.join(root, "flash", "xam.xex")
        if os.path.isfile(flash_xam):
            shutil.copyfile(flash_xam, root_xam)  # rekeyé par stage_assets (port_dashboard)
        elif own_xam:
            shutil.copyfile(own_xam, root_xam)
        else:
            if os.path.exists(root_xam):
                os.remove(root_xam)
            pd.log("avertissement : pas de $flash_xam.xex dans la mise à jour : shaders du HUD non générés")
    except pd.StageError as e:
        sys.exit(f"[import] ÉCHEC : {e}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    import_system_ext(root, a.update, a.system_ext)
    os.makedirs(os.path.join(root, "profiles"), exist_ok=True)  # profil par défaut : créé vierge par le Dashboard
    games = os.path.join(root, "games.toml")
    if not os.path.exists(games):
        with open(games, "w") as f:
            f.write("# Registre des jeux (voir games.example.toml). Décommenter / copier des entrées [game.<TitleID>].\n"
                    "library = true\n")
    if a.games_example and os.path.exists(a.games_example):
        shutil.copy(a.games_example, os.path.join(root, "games.example.toml"))
    if not os.path.exists(os.path.join(root, "flash", "shrdres.xzp")):
        pd.log("avertissement : pas de shrdres.xzp (--shrdres-xam absent) : icônes et chaînes partagées manquantes")
    if a.shrdres_xam and os.path.isfile(a.shrdres_xam) and not os.path.exists(os.path.join(root, "xam.xex")):
        # Les shaders HUD (interface XAM : Guide, boîtes) se traduisent depuis le xam.xex complet ;
        # generate_native_shaders() l'attend à la racine des données. Rekeyé (clé retail) : le
        # chargeur du Dashboard doit aussi pouvoir le déchiffrer où qu'il résolve game:\xam.xex.
        pd.run([sys.executable, os.path.join(pd.TOOLS, "xex_rekey.py"), a.shrdres_xam, os.path.join(root, "xam.xex")])
        pd.log("xam.xex (rekeyé) copié à la racine (--shrdres-xam) : shaders HUD générables, game:\\xam.xex lisible")
    with open(os.path.join(root, ".ready"), "w") as f:
        f.write("ok\n")
    pd.log(f"import terminé : {root}")
    if a.native_shaders:
        # Un échec de génération n'annule pas l'import : le Dashboard signale les shaders manquants au démarrage.
        generate_native_shaders(root)


if __name__ == "__main__":
    main()
