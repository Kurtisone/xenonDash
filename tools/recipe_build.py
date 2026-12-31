#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Moteur de recettes de XenonDash (P8, etape « Moteur de recettes »).

Voit un XEX de jeu, le recompile en natif au premier lancement avec la recette generique `games/_generic/` (la seule : aucun
jeu n'a de code a part), puis donne la commande de lancement (cache). Aucun fichier du jeu, shader ni code genere n'est ecrit dans le depot : tout vit dans le
cache `$XDG_DATA_HOME/xenondash/games/<TitleID>/<cle>/` (defaut ~/.local/share).

  recipe_build.py identify <default.xex>                identifie le XEX (TitleID, version, hachage de l'image decodee)
  recipe_build.py build    <default.xex|dossier|iso> [--force] [--stages a,b,...]   construit (ou reutilise) le cache
  recipe_build.py status   <default.xex|dossier|iso>    etat du cache (build.ok, cle, chemin, commande de lancement)
  recipe_build.py launch-info <default.xex|dossier|iso> JSON : commande + cwd du jeu construit, `built` (pour le Dashboard)
  recipe_build.py clean    <TitleID> [--all]            supprime le cache du jeu ; --all : aussi l'image extraite (`sources/`)

Etapes : identify, prepare, extract, scaffold, codegen, shaders, compile.
`status` et `launch-info` repondent vite : d'une image non extraite, ils ne lisent que default.xex (le Dashboard les arrete apres
120 s) ; l'extraction complete est l'etape `extract` de la construction.
La progression est ecrite dans `<cache>/progress.json` (et en lignes `[recipe] ...` sur la sortie) pour le Dashboard.
Format de la recette et flux : docs/jeux.md et docs/technique.md.
"""
import argparse
import collections
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import tomllib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import codegen_loop
import d3d_match
import func_discover
import game_store
import project_store
import runtime as xd_runtime
import xcontainer
from recipe_profiles import gen_generic_profile
from recipe_util import (JOB_GB, STAGES, Ahead, Progress, RecipeError, build_error, compiler_killed, data_home, free_gb, log,  # noqa: F401
                         log_since, mem_available_gb, mem_gb, read_json, run_logged, sha256_file, sha256_tree, sync_tree, tree_files, write_if_changed,
                         write_json, ccache_setup, ccache_works, stable_root, write_pch_sums)

ROOT = stable_root(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GENERIC = os.path.join(ROOT, "games", "_generic")
TOOLS = os.path.join(ROOT, "tools")
TEMPLATE = os.path.join(TOOLS, "templates", "game")
# Runtime (runtime/ du depot) : tools/runtime.py le construit ou le reconstruit si ses sources ont change (empreinte) ; dans
# l'AppImage, runtime precompile embarque (out/runtime/stage). RUNTIME n'est utilisable qu'apres runtime_bin().
RUNTIME = xd_runtime.runtime()
XENOSRECOMP = os.environ.get(
    "XD_XENOSRECOMP", os.path.join(ROOT, "ngpu_core", "translator", "build", "XenosRecomp", "XenosRecomp"))
XENOSRECOMP_DIR = os.path.dirname(os.path.dirname(os.path.dirname(XENOSRECOMP)))
RECIPE_SCHEMA = 1
ENGINE_REV = 2   # a incrementer quand la disposition des produits du cache (bin/, build.ok...) change
# Mode titre (XD_XAM, docs/jeux.md) : XAM 13604 recompile charge dans le processus du jeu. Sa table de dispatch (0x84000000) et celles de ses
# modules (0x84800000-0x856xxxxx) recouvriraient la table du jeu placee par defaut a la fin de son image (Kinect Adventures! : 0x83DE0000,
# ~37 Mo) : la table du jeu est deplacee au-dessus (le runtime refuse tout recouvrement au chargement).
XAM_TITLE_TABLE_BASE = 0x86000000
# Bibliotheques des modules de XAM 13604 recompiles (dashboards/2.0.13604.0) ; dashnui et dash.nuihub sont des modules du Dashboard.
XAM_LIBS_SKIP = ("libdash_dashnui.so", "libdash_dash_nuihub.so")


def xam_libs_dir():
    """Modules de XAM recompiles : XD_XAM_LIBS, sinon le Dashboard construit de ce depot, sinon celui de la copie principale (un worktree
    n'a en general que le runtime : sans repli, le jeu construit y demarrait sans XAM, imports refuses, ecran noir)."""
    if os.environ.get("XD_XAM_LIBS"):
        candidats = [os.environ["XD_XAM_LIBS"]]
    else:
        candidats = [os.path.join(r, "dashboards", "2.0.13604.0", "out", "build", "linux-amd64-relwithdebinfo")
                     for r in dict.fromkeys((ROOT, ROOT.split("/.claude/worktrees/")[0]))]
    return next((d for d in candidats if os.path.isfile(os.path.join(d, "libdash_xam.so"))), None)


def portable_bin(bin_dir):
    """Construction depuis l'AppImage (variables posees par AppRun) : le binaire du jeu doit tourner avec les bibliotheques de l'hote.
    XD_COMPAT_LIBS : libstdc++/libgcc_s de l'AppImage, copiees a cote de l'executable (RUNPATH $ORIGIN) quand celles de l'hote sont trop
    anciennes (AppRun ne la pose que dans ce cas). XD_GLIBC_COMPAT : tools/appimage/glibc_compat.py, qui abaisse les versions de
    symboles glibc exigees au-dela de la glibc de l'hote (fonctions mathematiques reversionnees par glibc 2.43/2.44, sysroot plus
    recent que SteamOS)."""
    compat = os.environ.get("XD_COMPAT_LIBS")
    if compat and os.path.isdir(compat):
        for f in sorted(os.listdir(compat)):
            if ".so" in f:
                shutil.copy(os.path.join(compat, f), bin_dir)
        log(f"bibliotheques de compatibilite copiees depuis {compat} (libstdc++ de l'hote trop ancienne)")
    tool = os.environ.get("XD_GLIBC_COMPAT")
    if tool and os.path.isfile(tool):
        host = os.confstr("CS_GNU_LIBC_VERSION").split()[-1]
        elfs = [os.path.join(bin_dir, f) for f in sorted(os.listdir(bin_dir))
                if os.path.isfile(os.path.join(bin_dir, f)) and open(os.path.join(bin_dir, f), "rb").read(4) == b"\x7fELF"]
        r = subprocess.run([sys.executable, "-I", tool, "--max", host] + elfs, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True)
        for line in r.stdout.splitlines():
            log(line)
        if r.returncode:
            log(f"AVERTISSEMENT : le jeu exige une glibc plus recente que celle de l'hote ({host}) : il risque de ne pas demarrer")


def xam_title_wanted():
    """XD_XAM=1/0 impose ; sinon oui pour tout titre : sur console XAM sert tous les jeux (connexion d'un profil, Guide, boites de
    message, sauvegardes), le HLE du runtime n'affiche aucune de ces interfaces. Renvoie (bool, raison)."""
    e = os.environ.get("XD_XAM")
    if e in ("0", "1"):
        return e == "1", f"XD_XAM={e}"
    return True, "XAM sert tous les titres"



# --------------------------------------------------------------------------------------------------
# Identification du XEX
# --------------------------------------------------------------------------------------------------
def xex_header(path):
    """TitleID, version, MediaID, classification (hexa) lus dans l'en-tete du XEX (en clair)."""
    with open(path, "rb") as f:
        head = f.read(0x40000)
    if head[:4] != b"XEX2":
        raise RecipeError(f"{path} n'est pas un XEX2")
    count = struct.unpack(">I", head[0x14:0x18])[0]
    opt = {}
    for i in range(count):
        k, v = struct.unpack(">II", head[0x18 + 8 * i:0x20 + 8 * i])
        opt[k] = v
    if 0x40006 not in opt:
        raise RecipeError("en-tete d'execution absent du XEX")
    media_id, version, base_version, title_id = struct.unpack(">IIII", head[opt[0x40006]:opt[0x40006] + 16])
    ratings = opt.get(0x40310)     # 64 octets, un par organisme ; controle parental du Dashboard (common/src/dash_parental.cpp)

    def ver(v):
        return f"{v >> 28}.{(v >> 24) & 0xF}.{(v >> 8) & 0xFFFF}.{v & 0xFF}"
    return {"title_id": f"{title_id:08X}", "media_id": f"{media_id:08X}", "version": ver(version),
            "base_version": ver(base_version), "ratings": head[ratings:ratings + 64].hex() if ratings else ""}


def decode_image(xex, work):
    """Image PE decodee (dechiffree/decompressee) par `runtime dump-xex` ; renvoie (chemin, sha256)."""
    out = os.path.join(work, "image")
    shutil.rmtree(out, ignore_errors=True)
    r = subprocess.run([runtime_bin(), "dump-xex", xex, out], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    bins = [f for f in os.listdir(out)] if os.path.isdir(out) else []
    bins = [f for f in bins if f.endswith(".bin")]
    if r.returncode != 0 or not bins:
        raise RecipeError("runtime dump-xex a echoue :\n" + r.stdout[-800:])
    p = os.path.join(out, bins[0])
    return p, sha256_file(p)


def identify(xex, work):
    info = xex_header(xex)
    image, digest = decode_image(xex, work)
    info["sha256_image"] = digest
    info["image"] = image
    return info


# --------------------------------------------------------------------------------------------------
# Recette
# --------------------------------------------------------------------------------------------------
def load_recipe():
    p = os.path.join(GENERIC, "recipe.toml")
    with open(p, "rb") as f:
        r = tomllib.load(f)
    if r.get("schema") != RECIPE_SCHEMA:
        raise RecipeError(f"{p} : schema {r.get('schema')} non gere (attendu {RECIPE_SCHEMA})")
    return r


_RUNTIME_READY = False


def runtime_bin():
    """runtime du runtime a jour : premier appel = tools/runtime.py ensure (reconstruction si les sources du runtime ont change ;
    rien a faire dans l'AppImage, runtime precompile)."""
    global _RUNTIME_READY
    if not _RUNTIME_READY:
        try:
            xd_runtime.ensure()
        except RuntimeError as e:
            raise RecipeError(f"runtime indisponible : {e}")
        _RUNTIME_READY = True
    return RUNTIME


def ensure_engine():
    """Moteur de recompilation a jour avant le calcul de la cle du cache (developpement seulement ; l'AppImage embarque des outils
    precompiles) : runtime (tools/runtime.py, reconstruit si ses sources ont change) et XenosRecomp (tools/build_xenosrecomp.sh,
    compilation incrementale de ngpu_core/translator/). XD_XENOSRECOMP designe un binaire fourni : rien a construire."""
    runtime_bin()
    script = os.path.join(TOOLS, "build_xenosrecomp.sh")
    if xd_runtime.packaged() or os.environ.get("XD_XENOSRECOMP") or not os.path.isfile(script):
        return
    r = subprocess.run(["bash", script], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode or not os.path.isfile(XENOSRECOMP):
        raise RecipeError("construction de XenosRecomp impossible :\n" + r.stdout[-1500:])


# Registres d'etat sortis de PPCContext vers des variables locales : -16 % d'instructions de clang, -21 % de code (Kinect Adventures!,
# 23/12). Le codegen verifie module par module qu'aucune fonction n'en herite (register_liveness.h) et garde les autres dans ctx.
LOCAL_REGISTERS = "".join(f"{n}_as_local = true\n" for n in ("cr", "xer", "ctr", "reserved"))


def runtime_id():
    """(empreinte du codegen, empreinte complete) des sources du runtime (tools/runtime.py). La premiere entre dans la cle du
    cache et le cachet du codegen (le code genere n'en depend pas autrement) ; la seconde dans build.ok (compilation)."""
    try:
        return xd_runtime.fingerprint("codegen"), xd_runtime.fingerprint()
    except RuntimeError as e:
        raise RecipeError(f"runtime indisponible : {e}")


def xenosrecomp_env(ngpu=False):
    """Environnement du traducteur : clé = microcode (celle du moteur), SPIR-V sans zstd ; ngpu : extension du rendu natif."""
    libs = (os.environ.get("XD_COMPAT_LIBS"), os.path.join(XENOSRECOMP_DIR, "thirdparty", "dxc-bin", "lib", "x64"), os.environ.get("LD_LIBRARY_PATH"))
    env = {"XENOS_RECOMP_MICROCODE_KEY": "1", "XENOS_RECOMP_NO_ZSTD": "1", "LD_LIBRARY_PATH": ":".join(p for p in libs if p)}
    return {**env, "XENOS_RECOMP_NGPU": "1"} if ngpu else env


def ngpu_shaders():
    """Shaders traduits avec l'extension du rendu natif (coordonnees en texels, niveau explicite, SetpInv, viewport coupe, vfetch hors
    en-tete) : tout jeu est rendu par ngpu_core, donc toujours ; XD_NGPU_SHADERS=0 pour comparer sans elle."""
    return os.environ.get("XD_NGPU_SHADERS", "1") != "0"


def copy_runtime_translator(bin_dir):
    """Traducteur a cote de l'executable d'un jeu generique (games/_generic/native/runtime_translate.h) : les shaders qu'un titre
    compile a l'execution (Trials HD) sont traduits pendant la partie. Copie, pas lien : le montage de l'AppImage a disparu quand le
    jeu tourne. Sans l'extension native (XD_NGPU_SHADERS=0, comparaison), rien."""
    if not ngpu_shaders():
        return
    here = os.path.dirname(XENOSRECOMP)
    dxc = os.path.join(here, "libdxcompiler.so")     # AppImage : a cote du binaire ; depot : thirdparty/dxc-bin
    if not os.path.isfile(dxc):
        dxc = os.path.join(XENOSRECOMP_DIR, "thirdparty", "dxc-bin", "lib", "x64", "libdxcompiler.so")
    files = (XENOSRECOMP, dxc, os.path.join(XENOSRECOMP_DIR, "XenosRecomp", "shader_common.h"))
    missing = [f for f in files if not os.path.isfile(f)]
    if missing:
        log(f"AVERTISSEMENT : traducteur de shaders incomplet ({', '.join(missing)}) : shaders manques traduits a la reconstruction seulement")
        return
    for f in files:
        shutil.copy(f, bin_dir)


def xenosrecomp_id():
    h = hashlib.sha256(b"ngpu" if ngpu_shaders() else b"")   # le mode de traduction compte : le changer retraduit et recompile
    common = os.path.join(XENOSRECOMP_DIR, "XenosRecomp", "shader_common.h")   # lu par XenosRecomp a l'execution
    if os.path.isfile(common):
        with open(common, "rb") as f:
            h.update(f.read())
    if os.path.isfile(XENOSRECOMP):   # hachage du binaire (pas seulement sa taille : un correctif peut garder la meme taille)
        with open(XENOSRECOMP, "rb") as f:
            for blk in iter(lambda: f.read(1 << 20), b""):
                h.update(blk)
    return h.hexdigest()[:12]


V3_FLAGS = {"avx", "avx2", "bmi1", "bmi2", "f16c", "fma", "abm", "movbe", "xsave"}   # x86-64-v3, noms de /proc/cpuinfo (abm = LZCNT)


def cpu_level(cpuinfo="/proc/cpuinfo"):
    """Niveau x86-64 du processeur qui compile, donc de celui qui joue : « v3 » (FMA materielle : `vmaddfp` arrondi une seule fois, comme
    la console) ou « v2 », aussi en cas de doute."""
    try:
        with open(cpuinfo, encoding="utf-8", errors="replace") as f:
            flags = next((set(l.partition(":")[2].split()) for l in f if l.partition(":")[0].strip() == "flags"), set())
    except OSError:
        flags = set()
    return "v3" if V3_FLAGS <= flags else "v2"


def built_level(ok):
    """Niveau d'une construction d'apres son build.ok (champ absent : avant 28/12, toujours v2)."""
    return ok.get("keyparts", {}).get("cpu", "v2")


KEEP_CACHES = 1   # cles de cache conservees par jeu, courante comprise (une ancienne cle pese 0,4 a 0,6 Go) ; XD_KEEP_CACHES pour changer


def purge_old_caches(title_id, current, keep=None, after_success=False):
    """Supprime les anciennes cles de cache d'un jeu : au-dela de `keep` (defaut KEEP_CACHES) cles construites (build.ok), et toutes les
    cles inachevees (echec, construction interrompue) sauf la plus recente (aucune apres un succes : `current` est alors
    construite) ; `current` toujours gardee. A appeler sous
    build.lock du jeu : aucune autre construction de ce jeu n'est alors en cours, une cle sans build.ok est donc finie."""
    keep = max(1, int(os.environ.get("XD_KEEP_CACHES", keep or KEEP_CACHES)))
    gdir = os.path.join(data_home(), "games", title_id)
    if not after_success and not os.path.isfile(os.path.join(gdir, current, "build.ok")):
        keep += 1   # cle courante pas encore construite : la derniere version jouable reste (« Jouer sans recompiler »)
    done, failed = [], []
    for n in os.listdir(gdir) if os.path.isdir(gdir) else []:
        d = os.path.join(gdir, n)
        if not re.fullmatch(r"[0-9a-f]{16}", n) or not os.path.isdir(d) or n == current:
            continue
        ok = os.path.join(d, "build.ok")
        if os.path.isfile(ok):
            done.append((os.path.getmtime(ok), n))
        else:
            failed.append((os.path.getmtime(d), n))
    done.sort(reverse=True)
    failed.sort(reverse=True)
    drop = [(n, "construite") for _, n in done[max(0, keep - 1):]] + [(n, "inachevee") for _, n in failed[0 if after_success else 1:]]
    for n, kind in drop:
        shutil.rmtree(os.path.join(gdir, n), ignore_errors=True)
        log(f"ancienne cle de cache {kind} supprimee : {n}")


def purge_prebuilt(root, current):
    """Ne garde que la cle `current` (et le verrou) ; a appeler sous ce verrou."""
    for n in os.listdir(root):
        if n not in (current, ".lock"):
            shutil.rmtree(os.path.join(root, n), ignore_errors=True)


HOST_LIBS = ("libngpu_core.a", "libplume.a", "libxd_host.a", "libxd_xam.a")
HOST_PROJECT = os.path.join(TOOLS, "templates", "host")
HOST_SHIPPED = os.path.join(ROOT, "out", "host")     # livre dans l'AppImage (tools/make_appimage.sh, commande `host`)
# Du traducteur (ngpu_core/translator/), seul le contrat avec le rendu est compile dans les jeux ; le reste a sa propre empreinte
# (xenosrecomp_id) et ne doit ni changer la cle de l'hote ni relancer la compilation.
NGPU_CONTRACT = os.path.join("translator", "XenosRecomp", "shader_common.h")


def ngpu_files(top):
    """(racine, chemin relatif) des fichiers de ngpu_core/, native_gpu/... : sans les outils, et du traducteur le seul contrat."""
    return [(root, r) for root, r in tree_files(top) if not r.startswith(("tools/", "translator/")) or r == NGPU_CONTRACT]


def host_key(flags, shipped):
    """Cle de l'hote commun : ses sources, le runtime, le compilateur, les options et la presence de libusb. Les options qui ne portent
    qu'un chemin de la toolchain sont ecartees : l'AppImage est montee ailleurs que la ou l'hote a ete construit. Hors AppImage, la racine
    des outils compte (common/ la garde en repli de XENONDASH_ROOT, que l'AppImage pose toujours)."""
    ver = subprocess.run(["clang++", "--version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True).stdout.splitlines()[0]
    files = [(ROOT, os.path.join("cmake", "xenondash_runtime.cmake"))]
    for top in ("ngpu_core", "common", "native_gpu", os.path.join("dashboards", "2.0.13604.0", "src"), os.path.relpath(HOST_PROJECT, ROOT)):
        files += [(ROOT, os.path.join(top, r)) for _, r in ngpu_files(os.path.join(ROOT, top)) if not r.startswith("tests/")]
    flags = " ".join(f for f in flags.split() if not f.startswith(("--sysroot=", "--gcc-install-dir=")) and f != "-no-canonical-prefixes")
    usb = bool(shutil.which("pkg-config")) and subprocess.run(["pkg-config", "--exists", "libusb-1.0"]).returncode == 0
    parts = [sha256_tree(files), runtime_id()[1], ver, flags, str(usb), str(ENGINE_REV), "" if shipped else ROOT]
    return hashlib.sha256("\0".join(parts).encode()).hexdigest()[:16]


def host_ready(d):
    return all(os.path.isfile(os.path.join(d, f)) for f in HOST_LIBS)


def build_host(root, key, env_flags, logp):
    """Construit l'hote commun (tools/templates/host) dans <root>/<key>/ ; renvoie ce dossier."""
    d, tmp = os.path.join(root, key), os.path.join(root, f"build-{key}")
    shutil.rmtree(tmp, ignore_errors=True)
    run_logged(["cmake", "-S", HOST_PROJECT, "-B", tmp, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang",
                "-DCMAKE_CXX_COMPILER=clang++", f"-DCMAKE_C_FLAGS={env_flags}", f"-DCMAKE_CXX_FLAGS={env_flags}"] + ccache_args(), logp)
    nice = ["nice", "-n", "15"] if shutil.which("nice") else []
    run_logged(nice + ["cmake", "--build", tmp, "-j", str(max(2, min(os.cpu_count() or 4, int(mem_available_gb() / JOB_GB))))], logp)
    out = d + ".tmp"
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    for f in HOST_LIBS:
        found = [os.path.join(dp, f) for dp, _, fs in os.walk(tmp) if f in fs]
        if not found:
            raise RecipeError(f"{f} introuvable apres la construction de l'hote commun")
        shutil.copy(found[0], out)
    shutil.rmtree(d, ignore_errors=True)
    os.rename(out, d)
    shutil.rmtree(tmp, ignore_errors=True)
    return d


def host_prebuilt(env_flags, logp):
    """Hote commun precompile : celui de l'AppImage si sa cle convient, sinon <donnees>/host_prebuilt/<cle>/, construit une fois et partage
    entre les jeux (seule la derniere cle reste : ils le lient en statique). None : le jeu le compile lui-meme."""
    if os.environ.get("XD_NO_HOST_PREBUILT"):
        return None
    try:
        shipped = os.path.join(HOST_SHIPPED, host_key(env_flags, True))
        if host_ready(shipped):
            log("hote commun : version precompilee livree avec les outils")
            return shipped
        key = host_key(env_flags, False)
        root = os.path.join(data_home(), "host_prebuilt")
        os.makedirs(root, exist_ok=True)
        shutil.rmtree(os.path.join(data_home(), "ngpu_prebuilt"), ignore_errors=True)    # ancien nom (jusqu'au 31/12/2026)
        import fcntl
        with open(os.path.join(root, ".lock"), "w") as lk:
            fcntl.flock(lk, fcntl.LOCK_EX)
            d = os.path.join(root, key)
            if not host_ready(d):
                log("hote commun : construction unique (partagee entre les jeux)")
                build_host(root, key, env_flags, logp)
            purge_prebuilt(root, key)
            return d
    except Exception as e:
        log(f"hote commun precompile indisponible ({type(e).__name__}: {e}) : compilation dans le jeu")
        return None


def ship_host(out, check=False):
    """Commande `host` (tools/make_appimage.sh) : l'hote commun pour chaque niveau de processeur, dans <out>/<cle>/. check : ne construit
    rien, echoue si une version manque (outils de l'AppImage : leur cle doit retrouver ce qui a ete construit depuis le depot)."""
    with open(os.path.join(ROOT, "games", "_generic", "recipe.toml"), "rb") as f:
        arch = tomllib.load(f)["build"]["arch_flags"]
    os.makedirs(out, exist_ok=True)
    keys = []
    for level, flags in arch.items():
        flags = (os.environ.get("CXXFLAGS", "") + " " + flags).strip()
        keys.append(host_key(flags, True))
        if not host_ready(os.path.join(out, keys[-1])):
            if check:
                raise RecipeError(f"hote commun {level} : cle {keys[-1]} absente de {out} ({', '.join(sorted(os.listdir(out)))})")
            build_host(out, keys[-1], flags, os.path.join(out, "host.log"))
        log(f"hote commun {level} : {keys[-1]}")
    if check:
        return
    for n in os.listdir(out):
        if n not in keys and n != "host.log":
            shutil.rmtree(os.path.join(out, n), ignore_errors=True)


def ccache_args():
    """ccache s'il est installe (cache de compilation partage entre constructions) ; sinon rien, sans erreur (un projet configure
    avec ccache en garderait le lanceur dans son cache)."""
    if not ccache_works():
        return ["-UCMAKE_C_COMPILER_LAUNCHER", "-UCMAKE_CXX_COMPILER_LAUNCHER"]
    return ["-DCMAKE_C_COMPILER_LAUNCHER=ccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=ccache"]


# games/changements.json : ce qu'une mise a jour change pour les jeux, annonce avant de recompiler. Ajouter une entree (n croissant)
# quand un changement compte pour le joueur.
CHANGES_LIMIT = 3   # n de l'entree a partir de laquelle un jeu construit connait la limite d'images


def changes():
    try:
        with open(os.path.join(ROOT, "games", "changements.json"), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return []


def change_level():
    return max((c["n"] for c in changes()), default=0)


def changes_text(since, lang, most=4):
    new = sorted((c for c in changes() if c["n"] > since), key=lambda c: -c["n"])
    return "\n".join("- " + c[lang] for c in new[:most])


def previous_build(b):
    """(dossier, build.ok) de la derniere construction jouable faite par une AUTRE version des outils (mise a jour), sinon None : un
    jeu de la version courante en retard sur ses shaders ou fonctions manques se reconstruit sans question."""
    exe = b.recipe["codegen"]["project"]
    gdir = os.path.dirname(b.cache)
    found = []
    for n in os.listdir(gdir) if os.path.isdir(gdir) else []:
        d = os.path.join(gdir, n)
        try:
            with open(os.path.join(d, "build.ok")) as f:
                ok = json.load(f)
        except (OSError, ValueError):
            continue
        # cache venu d'une machine plus recente : instruction illegale au lancement, a ne pas proposer
        if (os.path.isfile(os.path.join(d, "bin", exe)) and ok.get("xex") == b.info["sha256_image"]
                and built_level(ok) in ("v2", b.keyparts["cpu"])
                # ses donnees sont la : son image, ou (construction d'avant) l'extraction complete
                and (os.path.isfile(ok["data_root"]) if "data_root" in ok else not b.image)):
            found.append((os.path.getmtime(os.path.join(d, "build.ok")), d, ok))
    if not found:
        return None
    _, d, ok = max(found, key=lambda x: x[0])
    parts = ok.get("keyparts", {})
    current = (ok.get("key") == b.key and ok.get("recipe_rev") == recipe_rev(b.rdir)
               and built_level(ok) == b.keyparts["cpu"] and parts.get("xenosrecomp") == xenosrecomp_id() and parts.get("runtime") == runtime_id()[1])
    return None if current else (d, ok)


def recipe_codegen_rev(rdir, recipe):
    """Ce qui change le code genere : la section [codegen] de la recette et les fichiers de codegen."""
    h = hashlib.sha256()
    h.update(json.dumps(recipe.get("codegen", {}), sort_keys=True).encode())
    for name in recipe.get("codegen", {}).get("files", []):
        h.update(name.encode() + open(os.path.join(rdir, name), "rb").read())
    return h.hexdigest()[:12]


def recipe_rev(rdir):
    """Revision complete de la recette (tous ses fichiers) + du noyau de rendu : invalide la compilation incrementale."""
    files = [(rdir, r) for _, r in tree_files(rdir)]
    files += ngpu_files(os.path.join(ROOT, "ngpu_core"))
    # native_gpu/src (vk_backend.cpp : presentation, hud_front.cpp) est compile dans chaque jeu par le gabarit
    files += [(os.path.join(ROOT, "native_gpu"), r) for _, r in tree_files(os.path.join(ROOT, "native_gpu")) if r.startswith("src/")]
    files += [(TEMPLATE, r) for _, r in tree_files(TEMPLATE)] + [(HOST_PROJECT, r) for _, r in tree_files(HOST_PROJECT)]
    # common/ (accroches du noyau et de XAM : licence du titre...) est aussi lie dans chaque jeu
    files += [(os.path.join(ROOT, "common"), r) for _, r in tree_files(os.path.join(ROOT, "common"))]
    files += [(TOOLS, "recipe_profiles.py")]    # ecrit le profil et les crochets D3D compiles dans le jeu
    # le matcher, ses signatures et la boucle de codegen
    files += [(TOOLS, "d3d_match.py"), (TOOLS, "codegen_loop.py"), (TOOLS, "func_discover.py")] + [(TOOLS, os.path.join("d3d_signatures", f))
                                                                      for f in sorted(os.listdir(d3d_match.SIGDIR))]
    return hashlib.sha256((sha256_tree(files) + str(ENGINE_REV)).encode()).hexdigest()[:12]


def cache_key(info, recipe, rdir):
    rt_codegen, rt_full = runtime_id()
    # empreinte « codegen » du runtime seulement : une retouche du noyau HLE (implementations, audio, GPU...) garde la cle et le
    # code genere ; elle ne relance que la compilation (build.ok porte l'empreinte complete, Build.ok)
    # XenosRecomp n'entre PAS dans la cle : le code genere n'en depend pas (le stamp « codegen » ne le contient pas non plus) ; un
    # correctif du traducteur (11/12 : location Position 4) ne doit relancer que les shaders et la compilation (~2 min), pas le codegen
    # (~50 min sur le Deck). Il reste verifie dans build.ok (Build.ok) et dans le stamp « shaders ».
    # recipe_rev (moteur + gabarit + ngpu_core) n'entre PAS dans la cle : une retouche du moteur ne doit pas refaire le codegen
    # (~13 min). Elle reste verifiee dans build.ok (Build.ok) : elle ne relance que la compilation. « generic » : valeur d'origine,
    # gardee pour ne pas perimer les caches existants. Le niveau du processeur (« cpu ») n'y entre pas non plus : verifie dans build.ok,
    # il ne relance que la compilation.
    parts = [info["sha256_image"], str(recipe["schema"]), rt_codegen, recipe_codegen_rev(rdir, recipe), "generic"]
    return hashlib.sha256("|".join(parts).encode()).hexdigest()[:16], {
        "xex_image": info["sha256_image"], "runtime_codegen": rt_codegen, "runtime": rt_full, "xenosrecomp": xenosrecomp_id(),
        "codegen_rev": parts[-1], "cpu": cpu_level()}


# --------------------------------------------------------------------------------------------------
# Sources (dossier du jeu, ISO)
# --------------------------------------------------------------------------------------------------
CONTAINER_ERRORS = (xcontainer.FormatError, OSError, KeyError, ValueError, struct.error)


def ensure_default_xex(game):
    """Dossier extrait dans NOTRE cache : lien `default.xex` vers `Default.xex` (le runtime ouvre le nom en minuscules, sensible a la casse)."""
    x = xcontainer.default_xex(game)
    if x and os.path.basename(x) != "default.xex" and not os.path.lexists(os.path.join(game, "default.xex")):
        os.symlink(os.path.basename(x), os.path.join(game, "default.xex"))
    return os.path.join(game, "default.xex") if x else None


def resolve_source(arg, sources):
    """Renvoie (dossier du jeu, chemin de default.xex, image restant a extraire ou None, image d'origine (chemin, signature) ou None).
    Un dossier contenant default.xex et un .xex servent tels quels ; d'une image (ISO, STFS, GOD), seul default.xex est extrait ici,
    dans sources/src-<hachage du chemin> : identifier un jeu ne demande pas ses 7 Go. extract_source fait le reste, le temps de la
    construction : le jeu construit lit son image (prune_extraction)."""
    arg = os.path.abspath(os.path.expanduser(arg))
    if os.path.isdir(arg):
        package = xcontainer.pruned_source(arg)
        if package:     # extraction elaguee donnee comme source : ce n'est pas le jeu entier
            return resolve_source(package, sources)
        x = xcontainer.default_xex(arg)
        if x:
            return arg, x, None, None
    if arg.lower().endswith(".xex") and os.path.isfile(arg):
        package = xcontainer.pruned_source(os.path.dirname(arg))
        if package:
            return resolve_source(package, sources)
        return os.path.dirname(arg), arg, None, None
    if xcontainer.detect(arg) is None:
        raise RecipeError(f"source non reconnue : {arg} (dossier avec default.xex, .xex, ISO, STFS, GOD)")
    try:
        c = xcontainer.open(arg)
        try:
            if c.format == "tree":    # arborescence de paquets (<TitleID>/<type>/<paquet>) : le premier qui contient un XEX
                for name in [p["name"] for p in c.list()]:
                    try:
                        return resolve_source(os.path.join(arg, name), sources)
                    except RecipeError:
                        continue
                raise RecipeError(f"aucun jeu dans {arg}")
            xex = c.find_xex()
            if not xex:
                raise RecipeError(f"pas de default.xex dans {arg}")
            out = os.path.join(sources, "src-" + hashlib.sha256(arg.encode()).hexdigest()[:10])
            done = c.extracted(out)
            if not done:
                c.extract(out, only=[xex])
            return out, ensure_default_xex(out), None if done else arg, (arg, c._extract_sig())
        finally:
            c.close()
    except CONTAINER_ERRORS as e:
        raise RecipeError(f"lecture de {arg} impossible : {e}")


def extract_source(image, out, progress=None):
    """Extraction complete d'une image dans out (reprise apres une interruption)."""
    try:
        c = xcontainer.open(image)
        try:
            c.extract(out, progress)
        finally:
            c.close()
    except CONTAINER_ERRORS as e:
        raise RecipeError(f"extraction de {image} impossible : {e}")


def prune_extraction(package, out):
    """Le jeu construit lit son image : l'extraction ne sert qu'a la construction. Seul default.xex reste (identification, releves)."""
    try:
        c = xcontainer.open(package)
        try:
            return c.prune(out, [c.find_xex()])
        finally:
            c.close()
    except CONTAINER_ERRORS as e:
        raise RecipeError(f"menage de l'extraction de {package} impossible : {e}")


def source_size(image):
    c = xcontainer.open(image)
    try:
        return sum(f["size"] for f in c.list())
    finally:
        c.close()


def analysis_cache_path(digest):
    """Rapport d3d_match mis en cache : hachage de l'image decodee + revision du matcher et de ses signatures."""
    sig_rev = hashlib.sha256(b"".join(open(os.path.join(d3d_match.SIGDIR, f), "rb").read()
                                      for f in sorted(os.listdir(d3d_match.SIGDIR)) if f.endswith(".json"))
                             + open(d3d_match.__file__, "rb").read()).hexdigest()[:12]
    return os.path.join(data_home(), "analysis", f"{digest[:16]}-{sig_rev}.json")


def analyze_xex(xex, image_path=None):
    """Analyse D3D d'un XEX (mise en cache par hachage de l'image decodee). Renvoie le rapport de d3d_match.analyze."""
    tmp = os.path.join(data_home(), "tmp-analyze")
    os.makedirs(tmp, exist_ok=True)
    if image_path is None:
        image_path = decode_image(xex, tmp)[0]
    digest = sha256_file(image_path)
    cache = analysis_cache_path(digest)
    rep = read_json(cache)
    if rep:
        return rep
    img = d3d_match.Image(image_path, xex=xex)
    rep = d3d_match.analyze(img, d3d_match.load_signatures())
    rep.pop("_raw")
    rep["sha256_image"] = digest
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    write_json(cache, rep)
    shutil.rmtree(tmp, ignore_errors=True)
    return rep


def user_functions_path(title_id):
    """Fonctions imposees au codegen generique (decouvertes a l'execution ou declarees a la main) : jamais dans le depot."""
    return os.path.join(data_home(), "games", title_id, "missing_functions.toml")


def read_user_functions(title_id):
    out = {}
    p = user_functions_path(title_id)
    if os.path.isfile(p):
        for line in open(p):
            m = re.match(r'\s*"?0x([0-9A-Fa-f]{8})"?\s*=\s*(\{[^}]*\})', line)
            if m:
                out[int(m.group(1), 16)] = m.group(2)
    return out


def add_user_functions(title_id, addrs, why):
    """Declare des fonctions au codegen generique (missing_functions.toml) ; renvoie les adresses reellement ajoutees."""
    known = read_user_functions(title_id)
    new = sorted(a for a in set(addrs) if a not in known)
    if new:
        p = user_functions_path(title_id)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "a") as f:
            for a in new:
                f.write(f"0x{a:08X} = {{}}  # {why}\n")
    return new


# ligne de InvalidFunctionTrap (runtime/src/system/function_dispatcher.cpp) : appel indirect vers une adresse sans fonction
RUNTIME_CALL = re.compile(rb"Unregistered call to 0x([0-9A-Fa-f]{8})")


def runtime_calls(logs_dir):
    """Cibles d'appels indirects sans fonction relevees dans les journaux d'un jeu (lus par blocs : des centaines de Mo possibles)."""
    out = set()
    for f in os.listdir(logs_dir) if os.path.isdir(logs_dir) else []:
        if not f.endswith(".log"):
            continue
        tail = b""
        with open(os.path.join(logs_dir, f), "rb") as fh:
            for chunk in iter(lambda: fh.read(1 << 20), b""):
                buf = tail + chunk
                out.update(int(a, 16) for a in RUNTIME_CALL.findall(buf))
                tail = buf[-40:]     # une ligne a cheval sur deux blocs
    return out


def plausible_entry(data, base, text_lo, text_hi, a):
    """`a` peut-il commencer une fonction ? Dans le code, aligne, apres un blr, un bctr, un branchement sans retour ou du bourrage :
    un pointeur corrompu (milieu de fonction, donnees) declare au codegen pourrait empecher de reconstruire le jeu."""
    if a & 3 or not text_lo <= a < text_hi:
        return False
    if a == text_lo:
        return True
    prev, word = struct.unpack(">II", data[a - base - 4:a - base + 4])
    return word != 0 and (prev in (0, 0x4E800020, 0x4E800420) or (prev >> 26 == 18 and not prev & 1))


def harvest_runtime_calls(b):
    """Boucle jouer -> reconstruire : les fonctions atteintes par pointeur que l'analyse a manquees sont declarees au codegen.
    Renvoie les adresses ajoutees."""
    title = b.info["title_id"]
    found = runtime_calls(os.path.join(b.cache, "bin", "logs")) - set(read_user_functions(title))
    imgdir = os.path.join(b.cache, "image")
    binf = next((f for f in os.listdir(imgdir) if f.endswith(".bin")), None) if os.path.isdir(imgdir) else None
    if not found or not binf:
        return []
    img = d3d_match.Image(os.path.join(imgdir, binf), xex=b.xex)     # jamais un thunk d'import (docs/jeux.md : Skate plantait)
    lo, hi = func_discover.code_range(img)
    good = [a for a in found if a not in img.thunks and plausible_entry(img.data, img.base, lo, hi, a)]
    return add_user_functions(title, good, "appel sans fonction releve en jeu")


def extra_modules(game_dir, xex, image=None):
    """XEX secondaires et DLL du jeu (non recompiles par le mode generique) ; noms lus dans l'image tant qu'elle n'est pas extraite."""
    if image:
        c = xcontainer.open(image)
        try:
            names = [f["name"] for f in c.list()]
        finally:
            c.close()
    else:
        names = [os.path.relpath(os.path.join(dp, f), game_dir) for dp, _, files in os.walk(game_dir) for f in files]
    main = os.path.relpath(xex, game_dir).lower()      # « Default.xex » d'une image et son lien default.xex : le meme
    return sorted(n for n in names if n.lower().endswith((".xex", ".dll", ".xexp")) and n.lower() != main)[:50]


# --------------------------------------------------------------------------------------------------
# Etapes
# --------------------------------------------------------------------------------------------------

class Build:
    def __init__(self, source_arg, force=False, stages=None, jobs=None, container=None):
        self.force = force
        self.stages = stages or STAGES
        self.jobs = jobs
        self.container = container
        self.source_arg = source_arg
        self.t = {}

    # -- etape identify
    def do_identify(self):
        home = data_home()
        os.makedirs(home, exist_ok=True)
        self.game_dir, self.xex, self.image, self.package = resolve_source(self.source_arg, os.path.join(home, "sources"))
        self.info = xex_header(self.xex)
        tmp = os.path.join(home, "tmp-identify")
        os.makedirs(tmp, exist_ok=True)
        info = identify(self.xex, tmp)
        shutil.rmtree(tmp, ignore_errors=True)
        info["image"] = None
        self.info = info
        self.recipe, self.rdir = load_recipe(), GENERIC
        self.key, self.keyparts = cache_key(info, self.recipe, self.rdir)
        if os.environ.get("XD_CACHE_KEY"):
            # developpement : garder le meme dossier de cache d'une revision des outils a l'autre (les etapes restent invalidees par
            # leurs propres cachets) ; jamais utilise par le Dashboard
            self.key = os.environ["XD_CACHE_KEY"]
        self.cache = os.path.join(home, "games", info["title_id"], self.key)
        self.name = f"Jeu {info['title_id']}"
        return True

    def stamp(self, name):
        return os.path.join(self.cache, "stamps", name)

    def stamped(self, name, rev):
        p = self.stamp(name)
        return os.path.isfile(p) and open(p).read().strip() == rev

    def set_stamp(self, name, rev):
        os.makedirs(os.path.dirname(self.stamp(name)), exist_ok=True)
        open(self.stamp(name), "w").write(rev + "\n")

    def write_failure(self, prog, msg, details):
        """failure.json (etape, message, adresse, passe, derniers rejets, motifs expect absents) + reference dans progress.json.
        Le champ `error` de progress.json (affiche par la boite d'echec du Dashboard) porte la raison ; `failure` donne le fichier detaille."""
        path = os.path.join(self.cache, "failure.json")
        rec = {"stage": prog.state.get("stage", ""), "message": msg, "when": time.strftime("%F %T"), "elapsed_s": prog.state.get("elapsed_s")}
        rec.update(details or {})
        try:
            with open(path + ".tmp", "w") as f:
                json.dump(rec, f, indent=1)
            os.replace(path + ".tmp", path)
        except OSError as e:
            log(f"failure.json non ecrit : {e}")
            path = ""
        prog.update(error=msg, message="echec", failure=path)

    def missing_added(self):
        """Shaders manques d'une partie precedente que contient shaders/."""
        return (read_json(os.path.join(self.cache, "shaders", "info.json")) or {}).get("missing_added", 0)

    def ok(self):
        """Construction a jour ? Sinon la raison est journalisee (« reconstruction : ... ») : relance a chaque lancement = lire cette ligne."""
        p = os.path.join(self.cache, "build.ok")
        if not os.path.isfile(p):
            log("reconstruction : pas de build.ok")
            return False
        if not os.path.isfile(os.path.join(self.cache, "bin", self.recipe["codegen"]["project"])):
            log("reconstruction : executable absent du cache")
            return False
        try:
            with open(p) as f:
                ok = json.load(f)
            if "data_root" in ok:   # le jeu lit son image : la meme, au meme endroit
                if not self.package or [ok["data_root"], ok.get("data_sig")] != [self.package[0], self.package[1]]:
                    log(f"reconstruction : image du jeu changee ou deplacee ({ok['data_root']})")
                    return False
            elif self.image:        # jeu construit sur une extraction qui n'est plus la
                log(f"reconstruction : {self.image} n'est pas (ou plus) extrait")
                return False
            if ok.get("recipe_rev") != recipe_rev(self.rdir):
                log(f"reconstruction : recette/noyau de rendu changes ({ok.get('recipe_rev')} -> {recipe_rev(self.rdir)})")
                return False
            if ok.get("keyparts", {}).get("xenosrecomp") != xenosrecomp_id():   # traducteur change : shaders + compilation (pas de codegen)
                log("reconstruction : XenosRecomp change (shaders retraduits, codegen conserve)")
                return False
            if ok.get("keyparts", {}).get("runtime") != runtime_id()[1]:   # runtime reconstruit : recompiler le jeu (pas de codegen)
                log(f"reconstruction : runtime change ({ok.get('keyparts', {}).get('runtime')} -> {runtime_id()[1]})")
                return False
            if built_level(ok) != self.keyparts["cpu"]:   # cache copie d'une autre machine, ou construit avant le choix du niveau
                log(f"reconstruction : processeur x86-64-{built_level(ok)} -> {self.keyparts['cpu']} (codegen conserve)")
                return False
            # boucle jouer -> reconstruire : de nouveaux microcodes manques depuis la derniere construction
            missing = os.path.join(data_home(), "games", self.info["title_id"], "missing_shaders")
            now = len([f for f in os.listdir(missing) if f.endswith(".bin")]) if os.path.isdir(missing) else 0
            # nombre du dernier executable construit (build.ok), pas celui de shaders/ : une compilation interrompue apres la
            # traduction laisserait croire que l'executable les contient ; repli : build.ok d'avant ce champ
            was = ok["missing_added"] if "missing_added" in ok else self.missing_added()
            if now != was:
                log(f"reconstruction : shaders manques {was} -> {now} ({missing})")
                return False
            new_fn = set(read_user_functions(self.info["title_id"])) - set(ok.get("user_functions", []))
            if new_fn:
                log(f"reconstruction : {len(new_fn)} fonction(s) a declarer au codegen (missing_functions.toml)")
                return False
            return True
        except Exception as e:
            log(f"reconstruction : build.ok illisible ou cache incomplet ({e})")
            return False

    # -- etape prepare
    def do_prepare(self, prog):
        b = self.recipe.get("build", {})
        need_disk, need_ram = b.get("min_disk_gb", 40), b.get("min_ram_gb", 16)
        need_disk = float(os.environ.get("XD_MIN_DISK_GB", need_disk))   # abaisser pour un essai
        os.makedirs(self.cache, exist_ok=True)
        fd = free_gb(self.cache)
        errs = []
        if self.image:
            need_disk += self.image_bytes / 1e9
        if fd < need_disk:
            errs.append(f"espace disque : {fd:.0f} Go libres, {need_disk:.0f} Go necessaires")
        if mem_gb() < need_ram:
            log(f"avertissement : {mem_gb():.0f} Go de memoire, {need_ram} Go conseilles")
        for tool in ("clang", "clang++", "cmake", "ninja", "python3"):
            if not shutil.which(tool):
                errs.append(f"outil manquant : {tool}")
        try:
            runtime_bin()     # construit le runtime s'il est absent ou perime (developpement)
        except RecipeError as e:
            errs.append(str(e))
        if not os.path.isfile(XENOSRECOMP):
            errs.append(f"{XENOSRECOMP} manquant : XenosRecomp : tools/build_xenosrecomp.sh")
        if self.container:
            errs.append("l'option conteneur (--container) est documentee (docs/jeux.md) mais non implementee ici")
        if errs:
            raise RecipeError("preparation impossible :\n  - " + "\n  - ".join(errs))
        log(f"{fd:.0f} Go libres, {mem_gb():.0f} Go de memoire, cache : {self.cache}")

    # -- etape extract
    def do_extract(self, prog):
        """Le jeu n'est jamais copie dans le depot ; le cache memorise sa source (dossier du jeu, par chemin). Une image est extraite
        ici, avec sa progression."""
        src = {"game_dir": self.game_dir, "xex": self.xex, "needs": self.recipe.get("extract", {}).get("needs", [])}
        write_json(os.path.join(self.cache, "source.json"), src)      # avant : `clean --all` retrouve aussi une extraction interrompue
        if self.image:
            last = [0.0]

            def progress(done, total, name):
                if time.time() - last[0] >= 1.0 or done >= total:
                    last[0] = time.time()
                    prog.sub(done / max(1, total), f"extraction du jeu : {done >> 20}/{total >> 20} Mo")
            extract_source(self.image, self.game_dir, progress)
            self.image = None
        for n in src["needs"]:
            if not os.path.exists(os.path.join(self.game_dir, n)):
                raise RecipeError(f"{n} absent de {self.game_dir}")

    # -- etape scaffold
    def do_scaffold(self, prog):
        proj = os.path.join(self.cache, "project")
        os.makedirs(proj, exist_ok=True)
        r = self.recipe
        cg = r["codegen"]
        # sources de l'hote et de la facade, copiees depuis la recette (resynchronisees a chaque build)
        sync_tree(os.path.join(self.rdir, "src"), os.path.join(proj, "src"))
        if os.path.isdir(os.path.join(self.rdir, "native")):
            sync_tree(os.path.join(self.rdir, "native"), os.path.join(proj, "native"))
        for n in cg.get("files", []):
            shutil.copy(os.path.join(self.rdir, n), os.path.join(proj, n))
        gen = os.path.join(proj, "gen")
        os.makedirs(gen, exist_ok=True)
        name = cg["project"]
        self.scaffold_generic(proj, gen, name)
        # mode titre (XAM recompile dans le processus du jeu) : sources de l'hote, table de dispatch deplacee
        self.xam, why = xam_title_wanted()
        if self.xam and not xam_libs_dir():
            log(f"AVERTISSEMENT : XAM recompile voulu ({why}) mais libdash_xam.so introuvable (XD_XAM_LIBS) : le jeu demarrera "
                "sans XAM et ses imports xam.xex seront REFUSES (construire dashboards/2.0.13604.0)")
        log(f"XAM 13604 recompile dans le processus du jeu : {'oui' if self.xam else 'non'} ({why})")
        xam_dir = os.path.join(proj, "xam")
        if self.xam:
            sync_tree(os.path.join(self.rdir, "xam"), xam_dir)
        else:
            shutil.rmtree(xam_dir, ignore_errors=True)
        # manifeste Runtime
        files = list(cg.get("files", [])) + ["functions.generated.toml"]
        includes = ", ".join(f'"{n}"' for n in files)
        table = f"function_table_base = 0x{XAM_TITLE_TABLE_BASE:08X}\n" if self.xam else ""
        manifest = (f'[project]\nname = "{name}"\nsdk_version = "0.10.0"\ngame_root = "{self.game_dir}"\n\n'
                    f'[entrypoint]\nfile_path = "{self.xex}"\nout_directory_path = "{cg["out_directory"]}"\n'
                    f'{table}includes = [{includes}]\n{LOCAL_REGISTERS}')
        write_if_changed(os.path.join(proj, f"{name}_manifest.toml"), manifest)
        # CMakeLists du jeu depuis le gabarit
        t = open(os.path.join(TEMPLATE, "CMakeLists.txt")).read()
        t = t.replace("@NAME@", name).replace("@XENONDASH_ROOT@", ROOT).replace("@OUT@", cg["out_directory"])
        write_if_changed(os.path.join(proj, "CMakeLists.txt"), t)
        # configuration d'execution : runtime de la recette + game_data_root absolu (le jeu reste ou il est)
        rt = open(os.path.join(self.rdir, r.get("runtime", {}).get("file", "runtime.toml"))).read()
        rt = re.sub(r"(?m)^game_data_root\s*=.*\n", "", rt)
        # chaine TOML echappee : un nom d'image porte souvent une apostrophe
        rt += f"\ngame_data_root = {json.dumps(self.package[0] if self.package else self.game_dir, ensure_ascii=False)}\n"
        if self.xam and os.environ.get("XD_XAM_DATA"):
            # dossier de donnees du Dashboard 13604 (flash, disque dur, partition systeme etendue) ; defaut du jeu sinon
            rt += f"xam_data_root = '{os.path.abspath(os.environ['XD_XAM_DATA'])}'\n"
        write_if_changed(os.path.join(proj, f"{name}.runtime.toml"), rt)

    def scaffold_generic(self, proj, gen, name):
        """Analyse D3D de l'image (d3d_match), profil et crochets generes ; refus net si non rendable nativement."""
        imgdir = os.path.join(self.cache, "image")
        bins = [f for f in os.listdir(imgdir)] if os.path.isdir(imgdir) else []
        if not any(f.endswith(".bin") for f in bins):
            decode_image(self.xex, self.cache)
            bins = os.listdir(imgdir)
        self.image_path = os.path.join(imgdir, next(f for f in bins if f.endswith(".bin")))
        extra = extra_modules(self.game_dir, self.xex)
        if extra:
            log(f"avertissement : XEX secondaires/DLL du jeu non recompiles par le mode generique : {', '.join(extra[:8])}"
                + (" ..." if len(extra) > 8 else ""))
        rep = analyze_xex(self.xex, self.image_path)
        rep["extra_modules"] = extra
        write_json(os.path.join(self.cache, "analysis.json"), rep)
        found = len(rep["roles"])
        log(f"analyse D3D : XDK {rep['xdk']}, {found} fonctions retrouvees, manquantes : {rep['missing'] or 'aucune'}")
        if not rep["supported"]:
            log("mode flux de commandes (PM4) : GPU repris a sa frontiere materielle, rendu natif (" + rep["reason"] + ")")
        missing_dir = os.path.join(data_home(), "games", self.info["title_id"], "missing_shaders")
        genstage = os.path.join(self.cache, "gen.stage")
        shutil.rmtree(genstage, ignore_errors=True)
        os.makedirs(genstage)
        console_fps = self.recipe.get("console_fps", {}).get(self.info["title_id"], 0)
        hooked_roles = gen_generic_profile(rep, genstage, missing_dir, console_fps)
        pm4 = not rep["supported"]
        open(os.path.join(genstage, "xd_mode.generated.h"), "w").write(
            "#pragma once\n// genere par tools/recipe_build.py : source de dessin du frontal generique\nconstexpr bool kXdPm4Default = %s;\n" % ("true" if pm4 else "false"))
        json.dump({k: f"0x{a:08X}" for k, a in hooked_roles.items()}, open(os.path.join(self.cache, "hooked.json"), "w"), indent=1)
        open(os.path.join(genstage, "xd_project.h"), "w").write(f'#pragma once\n#include "generated/default/{name}_init.h"\n')
        for f in os.listdir(genstage):
            write_if_changed(os.path.join(gen, f), open(os.path.join(genstage, f)).read())
        shutil.rmtree(genstage, ignore_errors=True)
        # overrides initiaux : fonctions crochetees (declarees comme debuts de fonction) + setjmp/longjmp du CRT par signature
        crt = {k: int(rep["roles"][k]["addr"], 16) for k in ("setjmp", "longjmp")
               if k in rep["roles"] and rep["roles"][k]["confidence"] >= 0.85}
        hooked = {a: a for a in hooked_roles.values()}
        ov = os.path.join(proj, "functions.generated.toml")
        final = os.path.join(self.cache, "functions.final.toml")     # resultat de la boucle de codegen (relance sans refaire la boucle)
        if os.path.isfile(final):
            write_if_changed(ov, open(final).read())
        else:
            codegen_loop.write_overrides(ov + ".tmp", {}, hooked, {}, crt.get("setjmp"), crt.get("longjmp"),
                                         read_user_functions(self.info["title_id"]))
            write_if_changed(ov, open(ov + ".tmp").read())
            os.remove(ov + ".tmp")
        self.crt = crt
        self.report = rep

    @staticmethod
    def crt_roles(rep):
        return {k: int(v["addr"], 16) for k, v in rep["roles"].items()
                if k in ("setjmp", "longjmp") and v["confidence"] >= 0.85}

    @staticmethod
    def rtcrt_roles(rep):
        """Fonctions XAPI du jeu remplacees par celles du runtime ([rtcrt]) : les fibres, seulement si les cinq sont retrouvees."""
        got = {k: int(v["addr"], 16) for k, v in rep["roles"].items()
               if k in d3d_match.RTCRT_ROLES and v["confidence"] >= d3d_match.RTCRT_MIN_CONFIDENCE}
        return got if len(got) == len(d3d_match.RTCRT_ROLES) else {}

    def hooked_seeds(self):
        """Fonctions crochetees : declarees comme debuts de fonction des la 1re passe (le crochet exige __imp__sub_X)."""
        return {int(a, 16): int(a, 16) for a in json.load(open(os.path.join(self.cache, "hooked.json"))).values()}

    # -- etape codegen
    def do_codegen(self, prog):
        proj = os.path.join(self.cache, "project")
        name = self.recipe["codegen"]["project"]
        out = os.path.join(proj, self.recipe["codegen"]["out_directory"])
        rev = self.keyparts["codegen_rev"] + self.keyparts["runtime_codegen"]
        # ce qui change le code genere : la boucle, la decouverte, les fonctions crochetees/CRT/XAPI de l'analyse, les fonctions
        # declarees a l'execution ; pas le noyau de rendu ni la facade (une retouche de ngpu_core ne refait pas le codegen)
        rep_ = json.load(open(os.path.join(self.cache, "analysis.json")))
        loop_rev = sha256_tree([(TOOLS, "codegen_loop.py"), (TOOLS, "func_discover.py")])[:12]
        rev = self.keyparts["runtime_codegen"] + loop_rev + hashlib.sha256(json.dumps(
            [sorted(self.hooked_seeds()), sorted(self.crt_roles(rep_).items()), sorted(self.rtcrt_roles(rep_).items()),
             sorted(read_user_functions(self.info["title_id"]).items())]).encode()).hexdigest()[:12]
        if getattr(self, "xam", False):
            rev += f"t{XAM_TITLE_TABLE_BASE:08X}"   # table de dispatch deplacee (mode titre) : autre code genere
        if self.stamped("codegen", rev) and os.path.isfile(os.path.join(out, "sources.cmake")) and not self.force:
            log("codegen deja fait (cache)")
            return
        est = self.recipe.get("build", {}).get("estimate_minutes", {}).get("codegen", 10) * 60
        t0 = time.time()
        # progression : le codegen n'a pas de pourcentage ; on estime par le temps
        passes = {"i": 0, "n": 1}   # compteur de passes du codegen : entre dans le pourcentage (jamais en dessous de l'estime au temps)
        prog.tick_fn = lambda: prog.sub(min(0.95, max((time.time() - t0) / est, passes["i"] / max(1, passes["n"]))), None)
        runtime_bin()
        img = d3d_match.Image(os.path.join(self.cache, "image", next(f for f in os.listdir(os.path.join(self.cache, "image"))
                                                                      if f.endswith(".bin"))), xex=self.xex)
        crt = self.crt_roles(rep_)
        ldir = os.path.join(self.cache, "codegen_logs")
        os.makedirs(ldir, exist_ok=True)
        state = os.path.join(self.cache, "codegen_state.json")     # reprise : meme boucle, memes outils (sinon on repart de zero)
        srev = os.path.join(self.cache, "codegen_state.rev")
        if not (os.path.isfile(srev) and open(srev).read() == loop_rev) or self.force:
            if os.path.isfile(state):
                os.remove(state)
        open(srev, "w").write(loop_rev)
        try:
            stats = codegen_loop.run_loop(RUNTIME, xd_runtime.lib_dir(), proj, f"{name}_manifest.toml", out, f"{name}_init.cpp",
                                          img, os.path.join(proj, "functions.generated.toml"), ldir, crt.get("setjmp"),
                                          crt.get("longjmp"), log=log,
                                          tick=lambda i, n: (passes.update(i=i, n=n),
                                             prog.sub(min(0.95, max((time.time() - t0) / est, i / max(1, n))),
                                                      f"codegen, passe {i}/{n}")),
                                          extra=read_user_functions(self.info["title_id"]), seeds=self.hooked_seeds(),
                                          rtcrt=self.rtcrt_roles(rep_), state_path=state,
                                          discover=not os.environ.get("XD_NO_DISCOVER"))
        except codegen_loop.CodegenError as e:
            raise RecipeError(f"codegen : {e}", details=getattr(e, "details", None))
        json.dump(stats, open(os.path.join(self.cache, "codegen_stats.json"), "w"), indent=1)
        shutil.copy(os.path.join(proj, "functions.generated.toml"), os.path.join(self.cache, "functions.final.toml"))
        log(f"codegen : {stats['functions']} fonctions en {stats['iterations']} passes "
            f"({stats['unresolved']} cibles, {stats['pointer']} par pointeur dont {stats['static']} par decouverte statique, "
            f"{stats['continuations']} continuations, {stats['static_dropped']} candidats rejetes)")
        if not os.path.isfile(os.path.join(out, "sources.cmake")):
            raise RecipeError("codegen : sources.cmake absent")
        self.set_stamp("codegen", rev)

    # -- etape shaders
    def do_shaders(self, prog):
        proj = os.path.join(self.cache, "project")
        sh = os.path.join(self.cache, "shaders")
        rev = self.keyparts["xex_image"][:12] + self.keyparts["xenosrecomp"] + self.keyparts["runtime_codegen"]
        if self.stamped("shaders", rev) and os.path.isfile(os.path.join(sh, "shader_cache.cpp")) and not self.force:
            log("cache de shaders deja fait")
            return
        if self.recipe.get("shaders"):
            self.do_shaders_generic(prog, proj, sh)

    def do_shaders_generic(self, prog, proj, sh):
        """Recolte (balayage des fichiers du jeu et de l'image) + shaders manques d'une partie precedente."""
        missing = os.path.join(data_home(), "games", self.info["title_id"], "missing_shaders")
        nmiss = len([f for f in os.listdir(missing) if f.endswith(".bin")]) if os.path.isdir(missing) else 0
        try:
            analysis = json.load(open(os.path.join(self.cache, "analysis.json")))
            pm4 = not analysis["supported"]
        except (OSError, ValueError, KeyError):
            analysis, pm4 = {}, False
        nui = not pm4 and "RunCommandBuffer" in analysis.get("roles", {}) and "RunCommandBuffer" not in analysis.get("optional_missing", [])
        nui_missing = os.path.join(missing, "nui")
        nnui = len([f for f in os.listdir(nui_missing) if f.endswith(".bin")]) if os.path.isdir(nui_missing) else 0
        ngpu_ext = pm4 or ngpu_shaders()
        scan_rev = sha256_tree([(self.rdir, os.path.join("tools", "scan_shaders.py"))])[:12]     # balayeur retouche : autres conteneurs
        rev = self.keyparts["xex_image"][:12] + self.keyparts["xenosrecomp"] + self.keyparts["runtime_codegen"] + f"m{nmiss}s{scan_rev}" + ("n" if ngpu_ext else "") + (f"k{nnui}" if nui else "")
        if self.stamped("shaders", rev) and os.path.isfile(os.path.join(sh, "shader_cache.cpp")) and not self.force:
            log("cache de shaders deja fait")
            return
        shutil.rmtree(sh, ignore_errors=True)
        os.makedirs(sh)
        lp = os.path.join(self.cache, "shaders.log")
        inp = os.path.join(sh, "input")
        t0 = time.time()
        est = self.recipe.get("build", {}).get("estimate_minutes", {}).get("shaders", 6) * 60
        prog.tick_fn = lambda: prog.sub(min(0.95, (time.time() - t0) / est), None)
        prog.update(message="balayage des conteneurs de microcode (fichiers du jeu, image, shaders manques)")
        image = os.path.join(self.cache, "image", next(f for f in os.listdir(os.path.join(self.cache, "image")) if f.endswith(".bin")))
        run_logged([sys.executable, "-I", os.path.join(self.rdir, "tools", "scan_shaders.py"), self.game_dir, image, inp, missing, self.info["title_id"]], lp)
        prog.update(message="XenosRecomp (SPIR-V)")
        env = xenosrecomp_env(ngpu_ext)
        # cache disque par shader (partage entre les cles de cache du jeu) : un shader deja traduit n'est pas retraduit quand seuls
        # missing_shaders ou le codegen changent ; nom = binaire + shader_common.h + modes, les autres repertoires sont purges
        objs_root = os.path.join(data_home(), "games", self.info["title_id"], "shader_objs")
        objs_name = self.keyparts["xenosrecomp"] + ("n" if ngpu_ext else "") + "v2"
        env["XENOS_RECOMP_CACHE_DIR"] = os.path.join(objs_root, objs_name)
        if os.path.isdir(objs_root):
            for old in os.listdir(objs_root):
                if old != objs_name:
                    shutil.rmtree(os.path.join(objs_root, old), ignore_errors=True)
        run_logged([XENOSRECOMP, inp, os.path.join(sh, "shader_cache.cpp"),
                    os.path.join(XENOSRECOMP_DIR, "XenosRecomp", "shader_common.h")], lp, env=env)
        n = len(re.findall(r"(?m)^\t\{ 0x", open(os.path.join(sh, "shader_cache.cpp")).read()))
        log(f"{n} shaders dans le cache ({nmiss} issus de parties precedentes)")
        if nui:
            self.do_shaders_nui(prog, sh, image, nui_missing, dict(env), lp)
        json.dump({"shaders": n, "missing_added": nmiss}, open(os.path.join(sh, "info.json"), "w"))
        shutil.rmtree(inp, ignore_errors=True)
        self.set_stamp("shaders", rev)

    def do_shaders_nui(self, prog, sh, image, missing, env, lp):
        """Jeu Kinect : shaders de l'image du jeu (la NUI y est liee) traduits une 2e fois avec l'extension du rendu natif (lecture brute des
        sommets, export memoire), pour les tampons de commandes du suivi du squelette (native/nui_front.cpp)."""
        prog.update(message="shaders du suivi Kinect (SPIR-V)")
        out = os.path.join(sh, "nui")
        inp = os.path.join(out, "input")
        os.makedirs(out)
        run_logged([sys.executable, "-I", os.path.join(self.rdir, "tools", "scan_shaders.py"), "-", image, inp, missing], lp)
        env["XENOS_RECOMP_NGPU"] = "1"
        env.pop("XENOS_RECOMP_CACHE_DIR", None)   # une centaine de shaders : quelques secondes
        dest = os.path.join(out, "nui_shader_cache.cpp")
        run_logged([XENOSRECOMP, inp, dest, os.path.join(XENOSRECOMP_DIR, "XenosRecomp", "shader_common.h")], lp, env=env)
        n = len(re.findall(r"(?m)^\t\{ 0x", open(dest).read()))
        log(f"{n} shaders du suivi Kinect")
        shutil.rmtree(inp, ignore_errors=True)

    # -- etape compile
    def do_compile(self, prog):
        proj = os.path.join(self.cache, "project")
        bdir = os.path.join(proj, "out", "build")
        b = self.recipe.get("build", {})
        lp = os.path.join(self.cache, "compile.log")
        native = self.recipe.get("render", {}).get("mode") == "native"
        arch = b["arch_flags"][self.keyparts["cpu"]]
        cached = ccache_works()
        if cached:
            ccache_setup(self.cache)
        pre = host_prebuilt((os.environ.get("CXXFLAGS", "") + " " + arch).strip(), lp) if native else None
        cm = ["cmake", "-S", proj, "-B", bdir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
              "-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
              # concatene aux flags de l'environnement (CFLAGS/CXXFLAGS : -isystem et -resource-dir de la toolchain embarquee)
              f"-DCMAKE_C_FLAGS={(os.environ.get('CFLAGS', '') + ' ' + arch).strip()}",
              f"-DCMAKE_CXX_FLAGS={(os.environ.get('CXXFLAGS', '') + ' ' + arch).strip()}",
              "-DRUNTIME_ENABLE_TRACY=OFF", "-DRUNTIME_ENABLE_PERF_COUNTERS=OFF", "-DRUNTIME_RECOMP_DEBUG_INFO=none",
              "-DRUNTIME_CODEGEN_IN_BUILD=OFF",   # do_codegen vient de le faire ; sinon ninja refait une passe entiere avant de compiler
              f"-DXD_NATIVE_GPU={'ON' if native else 'OFF'}",
              f"-DXD_SHADER_CACHE={os.path.join(self.cache, 'shaders', 'shader_cache.cpp')}",
              f"-DXD_HOST_PREBUILT={pre or ''}", f"-DXD_XAM={'ON' if getattr(self, 'xam', False) else 'OFF'}"] + ccache_args()
        # pkg-config vient de la toolchain de l'AppImage, montee sous un chemin different a chaque lancement : le chemin garde
        # dans le cache CMake du jeu n'existe plus a la recompilation suivante (« PkgConfig::LIBUSB ... not found », 13/12)
        cm += ["-UPKG_CONFIG_EXECUTABLE", "-U__pkg_config*", "-ULIBUSB*", "-Upkgcfg_lib_*"]
        if getattr(self, "xam", False):
            # routage des imports xam.xex du jeu vers XAM recompile (definitions faibles ; common/ l'emporte quand il les accroche)
            run_logged([sys.executable, os.path.join(TOOLS, "gen_title_xam_imports.py"),
                        os.path.join(proj, self.recipe["codegen"]["out_directory"]), os.path.join(proj, "xam", "title_xam_imports.cpp")], lp)
        prog.sub(0.0, "configuration (cmake)")
        run_logged(cm, lp)
        os.environ.pop("CCACHE_PCH_EXTSUM", None)
        if cached and write_pch_sums(bdir, lambda cmd, env: run_logged(cmd, lp, env=env)):
            os.environ["CCACHE_PCH_EXTSUM"] = "1"
        jobs = self.jobs or int(b.get("jobs", 0)) or max(2, min(os.cpu_count() or 4, int(mem_available_gb() / JOB_GB)))
        log(f"compilation avec {jobs} taches")
        total = {"n": 0}
        rx = re.compile(r"^\[(\d+)/(\d+)\]")

        def on_line(line):
            m = rx.match(line)
            if m:
                a, n = int(m.group(1)), int(m.group(2))
                total["n"] = n
                prog.sub(a / n, f"compilation {a}/{n}")
        build_cmd = ["cmake", "--build", bdir, "-j", str(jobs), "--target", self.recipe["codegen"]["project"]]
        # priorite basse : le Deck (Dashboard ouvert pendant la compilation) reste reactif ; sans effet quand la machine est libre
        if shutil.which("nice"):
            build_cmd = ["nice", "-n", "15"] + build_cmd
        build_cmd += ["--", "-k", "0"]     # toutes les erreurs d'un coup (ninja s'arrete sinon au premier fichier en echec)
        started = os.path.getsize(lp)     # le journal est cumule : seule la sortie de cette construction decrit son echec
        rc = run_logged(build_cmd, lp, on_line=on_line, check=False)
        for _ in range(2):      # compilateur tue sans erreur de source (memoire : Skate, 19/12) : le reste seul, avec moins de taches
            text = log_since(lp, started)
            if rc == 0 or jobs == 1 or not compiler_killed(text):
                break
            jobs = max(1, jobs // 2)
            log(f"compilateur interrompu sans erreur de source : reprise avec {jobs} taches")
            build_cmd[build_cmd.index("-j") + 1] = str(jobs)
            started = os.path.getsize(lp)
            rc = run_logged(build_cmd, lp, on_line=on_line, check=False)
        # « use of undeclared identifier 'sub_XXXXXXXX' » = le codegen a emis un appel (branchement inconditionnel
        # vers un second point d'entree, Kinect Adventures! 0x82B33308) sans declarer la fonction. L'adresse devient une fonction
        # utilisateur, le codegen est refait (la boucle reprend son etat : une passe) puis la compilation reprend.
        repairs = 0
        patched = set()
        while rc != 0 and repairs < 4:
            text = open(lp, errors="replace").read()
            hits = re.findall(r"(/\S*?generated/default)/xdgame_recomp\.(\d+)\.cpp:\d+:\d+: error: use of undeclared identifier '(sub_[0-9A-F]{8})'", text)
            if not hits:
                break
            new_fn = add_user_functions(self.info["title_id"], [int(h[2][4:], 16) for h in hits], "compilation : appel d'une fonction non declaree")
            if new_fn:   # fonction inconnue du codegen : on la lui declare puis on refait la passe (la boucle reprend son etat)
                try:
                    os.remove(self.stamp("codegen"))
                except OSError:
                    pass
                self.do_codegen(prog)
            # Le codegen ne declare dans l'en-tete d'une partition (xdgame_funcs.N.h) que les fonctions qu'il voit appelees ;
            # un appel terminal conditionnel (bdz/bne vers une fonction, Kinect Adventures! 0x82D232F8) lui echappe : on ajoute
            # la declaration a l'en-tete de la partition fautive (idempotent, refait apres chaque codegen).
            todo = sorted({(h[0], h[1], h[2]) for h in hits if (h[1], h[2]) not in patched})
            if not new_fn and not todo:
                break
            repairs += 1
            todo = sorted({(h[0], h[1], h[2]) for h in hits})
            for d, num, fn in todo:
                hp = os.path.join(d, f"xdgame_funcs.{num}.h")
                try:
                    if f"DECLARE_RT_FUNC({fn});" not in open(hp).read():
                        with open(hp, "a") as f:
                            f.write(f"DECLARE_RT_FUNC({fn});\n")
                except OSError:
                    continue
                patched.add((num, fn))
            log(f"{len(set(h[2] for h in hits))} fonction(s) appelee(s) mais non declaree(s) ({len(new_fn)} nouvelle(s) au codegen, "
                f"{len(todo)} declaration(s) ajoutee(s) aux en-tetes, reparation {repairs}) : " + ", ".join(sorted(set(h[2] for h in hits))[:8]))
            run_logged(["cmake", "-S", proj, "-B", bdir], lp)
            started = os.path.getsize(lp)
            rc = run_logged(build_cmd, lp, on_line=on_line, check=False)
        if rc != 0:   # imports du XEX sans implementation (ordinaux inconnus) -> stubs generes, puis 2e passe
            text = open(lp, errors="replace").read()
            undef = sorted(set(re.findall(r"undefined (?:reference to|symbol:) [`']?(sub_[0-9A-F]{8})", text)))
            if not undef:
                raise build_error(build_cmd, rc, log_since(lp, started), lp)
            sp = os.path.join(proj, "gen", "auto_stubs.cpp")
            codegen_loop.write_auto_stubs(sp, undef)
            log(f"{len(undef)} import(s) inconnu(s) -> stubs generes (gen/auto_stubs.cpp)")
            run_logged(["cmake", "-S", proj, "-B", bdir], lp)
            run_logged(build_cmd, lp, on_line=on_line)
        # produits du cache : binaire + bibliotheques dans bin/ ; build.ok part d'abord : bin/ interrompu a mi-copie n'est pas a jour
        if os.path.isfile(os.path.join(self.cache, "build.ok")):
            os.remove(os.path.join(self.cache, "build.ok"))
        bin_dir = os.path.join(self.cache, "bin")
        shutil.rmtree(bin_dir, ignore_errors=True)
        os.makedirs(bin_dir)
        exe = self.recipe["codegen"]["project"]
        shutil.copy(os.path.join(bdir, exe), bin_dir)
        # libruntime.so : RUNPATH $ORIGIN, donc a cote du binaire (celle du runtime contre lequel le jeu vient d'etre lie)
        if not os.path.isfile(xd_runtime.library()):
            raise RecipeError(f"libruntime.so introuvable ({xd_runtime.library()})")
        shutil.copy(xd_runtime.library(), bin_dir)
        shutil.copy(os.path.join(proj, f"{exe}.runtime.toml"), os.path.join(bin_dir, f"{exe}.toml"))
        libs = xam_libs_dir() if getattr(self, "xam", False) else None
        if libs:
            # modules de XAM recompiles (dlopen a cote de l'executable, games/_generic/xam/xam_module_registry.cpp) ; produits locaux,
            # jamais versionnes
            n = 0
            for f in sorted(os.listdir(libs)):
                if f.startswith("libdash_") and f.endswith(".so") and f not in XAM_LIBS_SKIP:
                    shutil.copy(os.path.join(libs, f), bin_dir)
                    n += 1
            log(f"{n} modules de XAM recompiles copies depuis {libs}")
        copy_runtime_translator(bin_dir)
        portable_bin(bin_dir)
        # apres les retouches ELF de portable_bin : un fichier partage ne se modifie plus (tools/game_store.py)
        n, saved = game_store.share_libs(data_home(), bin_dir)
        log(f"base commune : {n} bibliotheques liees, {saved >> 20} Mo deja presents pour un autre jeu")

    # -- orchestration
    def drop_extraction(self):
        """Jeu construit qui lit son image : l'extraction de la construction, plusieurs Go, est retiree."""
        sources = os.path.realpath(os.path.join(data_home(), "sources"))
        if (not self.package or os.path.dirname(os.path.realpath(self.game_dir)) != sources
                or not os.path.isfile(os.path.join(self.game_dir, ".extracted.ok"))
                or "data_root" not in (read_json(os.path.join(self.cache, "build.ok")) or {})):
            return
        try:
            freed = prune_extraction(self.package[0], self.game_dir)
        except (OSError, RecipeError) as e:     # le jeu est construit : l'extraction reste, sans consequence
            log(f"menage de l'extraction ignore : {e}")
            return
        log(f"extraction retiree ({freed >> 20} Mo) : le jeu lit {self.package[0]}")

    def pack_project(self):
        try:
            packed = project_store.pack(self.cache, self.recipe["codegen"]["project"])
        except OSError as e:   # disque plein : le dossier reste tel quel, le jeu est construit
            log(f"rangement du dossier de construction ignore : {e}")
            return
        if packed:
            log(f"dossier de construction range : {packed[0] >> 20} -> {packed[1] >> 20} Mo (project.tar.gz)")

    def run(self):
        self.do_identify()
        info = self.info
        os.makedirs(self.cache, exist_ok=True)
        # un seul build a la fois par jeu (verrou libere a la fin du processus) : deux construction simultanees du meme jeu
        # s'ecraseraient dans le meme dossier de cache
        import fcntl
        gdir = os.path.dirname(self.cache)
        self._lockf = open(os.path.join(gdir, "build.lock"), "w")
        try:
            fcntl.flock(self._lockf, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise RecipeError(f"{self.name} : une autre construction de ce jeu est deja en cours (verrou {gdir}/build.lock)")
        try:
            purge_old_caches(info["title_id"], self.key)    # sous le verrou : les cles inachevees d'avant sont finies
        except OSError as e:
            log(f"purge des anciens caches ignoree : {e}")
        est = sum(self.recipe.get("build", {}).get("estimate_minutes", {"x": 30}).values()) * 60
        em = self.recipe.get("build", {}).get("estimate_minutes", {})
        self.image_bytes = source_size(self.image) if self.image else 0
        t_extract = max(10, self.image_bytes / 60e6)    # 60 Mo/s : carte SD ou disque dur vers le SSD
        est += t_extract - 10
        weights = {"identify": 3, "prepare": 3, "extract": t_extract, "scaffold": 5}
        weights.update({k: v * 60 for k, v in em.items() if k in STAGES})
        prog = Progress(self.cache, est, weights)
        prog.update(title_id=info["title_id"], name=self.name, cache=self.cache, source=self.game_dir, failure="")
        try:
            os.remove(os.path.join(self.cache, "failure.json"))    # echec d'une construction precedente : plus d'actualite
        except OSError:
            pass
        prog.start_heartbeat()
        if self.ok() and not self.force and self.stages == STAGES:
            log(f"{self.name} : cache a jour ({self.cache})")
            self.pack_project()     # caches construits avant le rangement
            self.drop_extraction()
            prog.update(done=True, percent=100.0, message="deja construit")
            return self.cache
        if project_store.unpack(self.cache):
            log("dossier de construction deballe (project.tar.gz)")
        t0 = time.time()
        steps = [("identify", None), ("prepare", self.do_prepare), ("extract", self.do_extract),
                 ("scaffold", self.do_scaffold), ("codegen", self.do_codegen), ("shaders", self.do_shaders),
                 ("compile", self.do_compile)]
        msgs = {"identify": f"XEX {info['title_id']} v{info['version']}",
                "prepare": "controles", "extract": "source du jeu",
                "scaffold": "analyse D3D (motifs de code) et projet",
                "codegen": "recompilation du XEX en C++ (runtime codegen)",
                "shaders": "cache de shaders (XenosRecomp)", "compile": "compilation native"}
        ahead = None
        try:
            for name, fn in steps:
                if name not in self.stages and not (name == "extract" and self.image):    # sans le jeu extrait, aucune etape n'est possible
                    continue
                prog.stage(name, msgs[name])
                t = time.time()
                if name == "codegen" and "shaders" in self.stages:
                    ahead = Ahead("shaders", self.do_shaders)
                if ahead and name == ahead.name:
                    self.t[name] = ahead.finish(prog)
                    continue
                if fn:
                    fn(prog)
                self.t[name] = round(time.time() - t, 1)
            if self.stages == STAGES:
                write_json(os.path.join(self.cache, "build.ok"), {
                    "title_id": info["title_id"], "name": self.name, "xex": info["sha256_image"], "version": info["version"], "key": self.key,
                    "keyparts": self.keyparts, "recipe_rev": recipe_rev(self.rdir), "seconds": self.t,
                    "built": time.strftime("%F %T"), "game_dir": self.game_dir, "missing_added": self.missing_added(),
                    "change": change_level(),
                    **({"data_root": self.package[0], "data_sig": self.package[1]} if self.package else {}),
                    "user_functions": sorted(read_user_functions(info["title_id"]))})
            if self.stages == STAGES:
                try:
                    purge_old_caches(info["title_id"], self.key, after_success=True)
                    game_store.prune(data_home())
                except OSError as e:
                    log(f"purge des anciens caches ignoree : {e}")
                self.pack_project()
                self.drop_extraction()
            prog.update(done=True, percent=100.0, message="termine", stage_times=self.t)
            log(f"{self.name} : " + (f"construit en {time.time() - t0:.0f} s" if self.stages == STAGES else
                                    "etapes " + ",".join(self.stages) + f" faites en {time.time() - t0:.0f} s") + f" ({self.cache})")
        except RecipeError as e:
            self.write_failure(prog, str(e), getattr(e, "details", {}))
            raise
        except Exception as e:   # toute autre exception : cause dans le journal (build.log) et dans progress.json
            import traceback
            tb = traceback.format_exc()
            print(f"[recipe] ERREUR INTERNE ({type(e).__name__}) :\n{tb}", file=sys.stderr, flush=True)
            msg = f"erreur interne : {type(e).__name__}: {e} (voir build.log)"
            self.write_failure(prog, msg, {"traceback": tb.splitlines()[-15:]})
            raise RecipeError(msg) from e
        return self.cache


GAME_LOG_RUNS = 3              # executions dont les journaux du jeu (bin/logs/<exe>_NNN.log) sont gardes
GAME_LOG_BUDGET = 256 << 20    # octets au plus pour bin/logs ; XD_GAME_LOG_MB pour changer


def prune_game_logs(logs_dir, runs=GAME_LOG_RUNS, budget=None):
    """Journaux du jeu (le runtime en ouvre un par execution, sans plafond) : garde les `runs` dernieres executions dans `budget`
    octets ; la plus recente est toujours gardee, tronquee a `budget` (debut garde : demarrage) si elle le depasse seule.
    Appele au lancement (launch-info), jeu arrete."""
    budget = budget or int(os.environ.get("XD_GAME_LOG_MB", 0)) << 20 or GAME_LOG_BUDGET
    by_run = collections.defaultdict(list)
    for f in os.listdir(logs_dir) if os.path.isdir(logs_dir) else []:
        m = re.fullmatch(r"(.+)_(\d+)(\.[^/]*)?\.log", f)
        if m and os.path.isfile(os.path.join(logs_dir, f)):
            by_run[(m.group(1), int(m.group(2)))].append(os.path.join(logs_dir, f))
    order = sorted(by_run, key=lambda k: max(os.path.getmtime(p) for p in by_run[k]), reverse=True)
    total = 0
    for i, k in enumerate(order):
        size = sum(os.path.getsize(p) for p in by_run[k])
        if i == 0:
            for p in by_run[k]:
                if os.path.getsize(p) > budget:
                    with open(p, "r+b") as f:
                        f.truncate(budget)
                        f.seek(0, 2)
                        f.write(f"\n[xenondash] journal tronque a {budget >> 20} Mo (taille d'origine plus grande)\n".encode())
            total = min(size, budget)
        elif i < runs and total + size <= budget:
            total += size
        else:
            for p in by_run[k]:
                os.remove(p)


def launch_info(b):
    exe = b.recipe["codegen"]["project"]
    try:    # avant la purge des journaux et avant b.ok()
        new = harvest_runtime_calls(b)
        if new:
            print(f"[recipe] fonctions manquees relevees en jeu : {', '.join(f'0x{a:08X}' for a in new[:8])} ({len(new)})",
                  file=sys.stderr)
    except (OSError, ValueError, KeyError) as e:    # stdout = JSON lu par le Dashboard
        print(f"[recipe] releve des appels sans fonction ignore : {e}", file=sys.stderr)
    try:
        prune_game_logs(os.path.join(b.cache, "bin", "logs"))
    except OSError as e:    # stdout = JSON lu par le Dashboard
        print(f"[recipe] purge des journaux du jeu ignoree : {e}", file=sys.stderr)
    out = {"title_id": b.info["title_id"], "name": b.name, "native": f"./{exe}",
           "cwd": os.path.join(b.cache, "bin"), "cache": b.cache, "built": b.ok(),
           "ratings": b.info.get("ratings", "")}
    previous = None if out["built"] else previous_build(b)
    if previous:    # le Dashboard propose « Recompiler » ou « Jouer sans recompiler »
        d, ok = previous
        since = ok.get("change", 0)
        out.update(previous_cwd=os.path.join(d, "bin"), previous_limit=since >= CHANGES_LIMIT,
                   update_rev=f"{b.key}-{recipe_rev(b.rdir)}-{xenosrecomp_id()}",
                   changes_fr=changes_text(since, "fr"), changes_en=changes_text(since, "en"))
    return out


def identify_report(source):
    """identify : TitleID, version, hachage, XDK, fonctions D3D retrouvees ou manquantes, verdict."""
    home = data_home()
    game_dir, xex, image, _ = resolve_source(source, os.path.join(home, "sources"))
    tmp = os.path.join(home, "tmp-identify")
    os.makedirs(tmp, exist_ok=True)
    info = identify(xex, tmp)
    decoded = info.pop("image", None)
    rep = analyze_xex(xex, decoded)
    shutil.rmtree(tmp, ignore_errors=True)
    info["xdk"] = rep["xdk"]
    info["static_libraries"] = rep["libs"]
    info["d3d"] = {"found": rep["roles"], "missing": rep["missing"], "weak": rep["weak"], "offsets": rep["offsets"],
                   # lot B2 : disposition de l'ombre, roles facultatifs absents, sources des decalages (absents des analyses en cache anciennes)
                   "layout": rep.get("layout"), "optional_missing": rep.get("optional_missing", []),
                   "offset_sources": rep.get("offset_sources", {})}
    info["supported"] = True   # aucun refus : sans fonctions D3D reconnues le jeu est rendu depuis son flux de commandes
    info["reason"] = ""
    if not rep["supported"]:
        info["mode_note"] = "mode flux de commandes (PM4) : " + rep["reason"]
    try:
        info["extra_modules"] = extra_modules(game_dir, xex, image)
    except CONTAINER_ERRORS as e:
        raise RecipeError(f"lecture de {image} impossible : {e}")
    if info["extra_modules"]:
        info["note"] = "XEX secondaires/DLL presents : non recompiles"
    return info


def clean(title_id, everything=False):
    """Supprime le cache d'un jeu ; everything : aussi son image extraite (plusieurs Go, refaite a la construction suivante)."""
    if not re.fullmatch(r"[0-9A-Fa-f]{8}", title_id):    # un nom vide ou « .. » viserait un autre dossier
        raise RecipeError(f"TitleID attendu (8 chiffres hexadecimaux) : {title_id!r}")
    d = os.path.join(data_home(), "games", title_id.upper())
    sources = os.path.realpath(os.path.join(data_home(), "sources"))
    extracted = set()
    for key in os.listdir(d) if os.path.isdir(d) else []:
        game = (read_json(os.path.join(d, key, "source.json")) or {}).get("game_dir", "")
        if game and os.path.dirname(os.path.realpath(game)) == sources:    # jamais le dossier de l'utilisateur
            extracted.add(os.path.realpath(game))
    shutil.rmtree(d, ignore_errors=True)
    game_store.prune(data_home())
    log(f"cache supprime : {d}")
    for game in sorted(extracted):
        if everything:
            shutil.rmtree(game, ignore_errors=True)
            log(f"image extraite supprimee : {game}")
        else:
            log(f"image extraite gardee ({game}) : --all pour la supprimer")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("identify")
    a.add_argument("source")
    for n in ("build", "status", "launch-info"):
        s = sub.add_parser(n)
        s.add_argument("source")
        if n == "build":
            s.add_argument("--force", action="store_true")
            s.add_argument("--stages", default="")
            s.add_argument("--jobs", type=int, default=0)
            s.add_argument("--container", action="store_true")
    c = sub.add_parser("clean")
    c.add_argument("title_id")
    c.add_argument("--all", action="store_true", help="aussi l'image du jeu extraite par une construction (sources/)")
    h = sub.add_parser("host", help="hote commun precompile, livre dans l'AppImage")
    h.add_argument("out")
    h.add_argument("--check", action="store_true", help="ne construit rien, echoue si une version manque")
    args = ap.parse_args()
    try:
        if args.cmd == "host":
            ship_host(os.path.abspath(args.out), args.check)
            return 0
        if args.cmd == "clean":
            clean(args.title_id, args.all)
            return 0
        if args.cmd == "identify":
            print(json.dumps(identify_report(args.source), indent=1))
            return 0
        if args.cmd == "build":
            ensure_engine()     # avant la cle du cache : elle depend du runtime et de XenosRecomp
        b = Build(args.source, force=getattr(args, "force", False),
                  stages=[s for s in getattr(args, "stages", "").split(",") if s] or None,
                  jobs=getattr(args, "jobs", None), container=getattr(args, "container", False))
        if args.cmd == "build":
            b.run()
            return 0
        b.do_identify()
        if args.cmd == "status":
            print(json.dumps({"cache": b.cache, "built": b.ok(), "key": b.key}, indent=1))
        else:
            print(json.dumps(launch_info(b)))
        return 0
    except RecipeError as e:
        print(f"[recipe] ERREUR : {e}", file=sys.stderr, flush=True)
        return 1
    except Exception as e:   # exception inattendue hors construction : cause dans le journal, code de sortie 1
        import traceback
        print(f"[recipe] ERREUR INTERNE ({type(e).__name__}) :\n{traceback.format_exc()}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
