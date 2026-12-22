#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runtime de XenonDash (runtime/ : bibliothèque libruntime, outil de codegen runtime) : construction automatique.

Le runtime fait partie du dépôt. Tous ses consommateurs (Dashboards, éditeur d'avatar, jeux recompilés par
tools/recipe_build.py, outils de codegen, AppImage) passent par ce module, qui le construit ou le reconstruit
quand ses sources changent. Rien n'est à installer à la main.

  tools/runtime.py ensure [--force] [-q]   construit le runtime si l'empreinte de ses sources a changé
  tools/runtime.py status                  à jour / à reconstruire / absent (code de retour 0 si à jour)
  tools/runtime.py fingerprint [--codegen] empreinte des sources (complète, ou celle qui change le code généré)
  tools/runtime.py path [runtime|lib|package|stage]   chemin d'un produit (après ensure)
  tools/runtime.py runtime <arguments...>  lance runtime (après ensure)
  tools/runtime.py test                    construit et lance les tests catch2 du runtime (out/runtime/tests)

Produits (non versionnés) : out/runtime/build (arbre CMake, Ninja, Release) et out/runtime/stage (bin/runtime,
lib/libruntime.so, lib/cmake/runtime, include/, fingerprint.json). Les projets CMake les importent par
cmake/xenondash_runtime.cmake.

Empreinte : sha256 du contenu de runtime/ qui entre dans la construction (src, include, resources, cmake, CMakeLists,
dépendances internes de thirdparty), des commits des sous-modules de runtime/thirdparty, du compilateur et des options.
L'empreinte « codegen » n'en garde que ce qui change le code produit par runtime (le codegen et ses tables d'exports, pas
les implémentations HLE du noyau, l'audio, le GPU, l'interface ni les entrées) : recipe_build.py en dérive la clé du
codegen d'un jeu (une retouche du noyau HLE ne refait que la compilation du jeu, pas ses ~20 min de codegen).

Copie empaquetée (AppImage) : runtime/ n'y contient que les tables d'exports et les en-têtes libmspack ; le runtime
précompilé (out/runtime/stage) est embarqué tel quel avec son fingerprint.json, sans reconstruction possible.
"""
import argparse
import fcntl
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

import sous_modules

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "runtime")
OUT = os.path.join(ROOT, "out", "runtime")
BUILD = os.path.join(OUT, "build")
STAGE = os.path.join(OUT, "stage")
STAMP = os.path.join(STAGE, "fingerprint.json")
LAYOUT_REV = 1   # à incrémenter si la disposition de out/runtime ou les options de construction changent

# Ce qui entre dans la construction (le reste de runtime/ : docs, scripts, tests, tools/binutils, n'y entre pas).
TREES = ["src", "include", "resources", "cmake"]
FILES = ["CMakeLists.txt", "thirdparty/CMakeLists.txt"]
# Sous-dossiers de runtime/ exclus de l'empreinte du codegen : implémentations exécutées par le jeu, jamais par runtime.
# Le codegen ne lit du noyau que les noms et types des exports (export_table*.inc, kernel_init.cpp).
CODEGEN_SKIP_DIRS = ["src/audio", "src/graphics", "src/input", "src/ui", "src/system/xam",
                     "include/runtime/audio", "include/runtime/graphics", "include/runtime/input", "include/runtime/ui"]
CODEGEN_SKIP_THIRDPARTY = {"FFmpeg", "ffmpeg-overlay", "sdl3", "imgui", "glslang", "spirv-tools", "spirv-headers",
                           "vulkan-headers", "vulkan-memory-allocator", "tracy",
                           "renderdoc", "stb", "libmspack", "catch2"}
# Fichiers du codegen sans effet sur le code d'un jeu (commande `runtime recompile-tests` des tests du runtime)
CODEGEN_SKIP_FILES = {"src/cli/commands/test_recompiler.cpp"}
HASH_SUFFIXES_SKIP = (".pyc", ".md")


def log(msg, quiet=False):
    if not quiet:
        print(f"[runtime] {msg}", file=sys.stderr, flush=True)


def packaged():
    """Copie empaquetée (AppImage) : pas de sources à construire, seulement le runtime précompilé."""
    return not os.path.isfile(os.path.join(SRC, "CMakeLists.txt"))


def compiler():
    return os.environ.get("XD_RUNTIME_CXX") or shutil.which("clang++") or "clang++"


def c_compiler():
    return os.environ.get("XD_RUNTIME_CC") or shutil.which("clang") or "clang"


def env_ccache():
    """Réglages de ccache pour ce dépôt, passés par l'environnement (dans les options CMake, la racine changerait
    l'empreinte d'un worktree à l'autre) : en-têtes précompilés acceptés.
    ⚠ Ne pas partager d'un dossier à l'autre ce qui utilise un en-tête précompilé : clang y garde des chemins absolus,
    l'objet repris ailleurs voit deux fois les mêmes en-têtes (« redefinition of ... »)."""
    return {"CCACHE_SLOPPINESS": "pch_defines,time_macros,include_file_mtime,include_file_ctime"}


def cmake_args():
    """Options de configuration du runtime (Release, -march=x86-64-v2 comme les Dashboards). CFLAGS/CXXFLAGS de l'environnement
    (conteneur : --gcc-install-dir) sont ajoutés ; ccache sert de lanceur s'il est installé (XD_NO_CCACHE=1 pour s'en passer).
    Le dossier d'installation (stage) est toujours le dernier élément."""
    flags = os.environ.get("XD_RUNTIME_FLAGS", "-march=x86-64-v2")
    cflags = (os.environ.get("CFLAGS", "") + " " + flags).strip()
    cxxflags = (os.environ.get("CXXFLAGS", "") + " " + flags).strip()
    ccache = bool(shutil.which("ccache")) and not os.environ.get("XD_NO_CCACHE")
    if ccache:
        os.environ.update(env_ccache())   # hérité par la construction
        cflags += " -Xclang -fno-pch-timestamp"      # sans quoi ccache refuse les en-têtes précompilés
        cxxflags += " -Xclang -fno-pch-timestamp"
    args = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_C_COMPILER={c_compiler()}", f"-DCMAKE_CXX_COMPILER={compiler()}",
            f"-DCMAKE_C_FLAGS={cflags}", f"-DCMAKE_CXX_FLAGS={cxxflags}"]
    if ccache:
        args += ["-DCMAKE_C_COMPILER_LAUNCHER=ccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=ccache"]
    else:   # un arbre configuré avec ccache garderait le lanceur dans son cache
        args += ["-UCMAKE_C_COMPILER_LAUNCHER", "-UCMAKE_CXX_COMPILER_LAUNCHER"]
    return args + [f"-DCMAKE_INSTALL_PREFIX={STAGE}"]


def _submodules(tous=False):
    """{chemin relatif à runtime/ : commit} des sous-modules de runtime/thirdparty (d'après .gitmodules du dépôt) ;
    sans `tous`, sans les optionnels (sous_modules.OPTIONNELS)."""
    gm = os.path.join(ROOT, ".gitmodules")
    paths = []
    if os.path.isfile(gm):
        for line in open(gm, encoding="utf-8"):
            line = line.strip()
            if line.startswith("path = runtime/"):
                paths.append(line[len("path = runtime/"):])
    out = {}
    for rel in paths:
        if not tous and "runtime/" + rel in sous_modules.OPTIONNELS:
            continue    # absents ou non : sans effet sur le build Linux (macOS / tests catch2), hors empreinte
        d = os.path.join(SRC, rel)
        out[rel] = _head(d)
    return out


def _head(d):
    """Commit extrait d'un sous-module, lu dans son dossier git (sans lancer git) ; « absent » s'il n'est pas initialisé."""
    dotgit = os.path.join(d, ".git")
    try:
        if os.path.isfile(dotgit):
            gd = open(dotgit).read().strip()
            gd = os.path.normpath(os.path.join(d, gd.split(":", 1)[1].strip())) if gd.startswith("gitdir:") else None
        elif os.path.isdir(dotgit):
            gd = dotgit
        else:
            return "absent"
        head = open(os.path.join(gd, "HEAD")).read().strip()
        if not head.startswith("ref:"):
            return head
        ref = head.split(":", 1)[1].strip()
        p = os.path.join(gd, ref)
        if os.path.isfile(p):
            return open(p).read().strip()
        packed = os.path.join(gd, "packed-refs")
        if os.path.isfile(packed):
            for line in open(packed):
                if line.rstrip().endswith(" " + ref):
                    return line.split()[0]
        return "ref:" + ref
    except OSError:
        return "illisible"


def _files(codegen):
    """(chemin relatif, chemin absolu) des fichiers de runtime/ qui entrent dans l'empreinte, triés."""
    subs = set(_submodules(tous=True))
    out = []
    for rel in FILES:
        p = os.path.join(SRC, rel)
        if os.path.isfile(p):
            out.append((rel, p))
    roots = list(TREES)
    tp = os.path.join(SRC, "thirdparty")
    if os.path.isdir(tp):
        for n in sorted(os.listdir(tp)):
            rel = f"thirdparty/{n}"
            if os.path.isdir(os.path.join(tp, n)) and rel not in subs and not (codegen and n in CODEGEN_SKIP_THIRDPARTY):
                roots.append(rel)
    for top in roots:
        base = os.path.join(SRC, top)
        for dp, dns, fns in os.walk(base):
            rdp = os.path.relpath(dp, SRC)
            dns[:] = sorted(d for d in dns if d not in ("__pycache__", ".git", "out"))
            if codegen:
                dns[:] = [d for d in dns if os.path.join(rdp, d) not in CODEGEN_SKIP_DIRS]
            for f in sorted(fns):
                if f.endswith(HASH_SUFFIXES_SKIP):
                    continue
                rel = os.path.join(rdp, f)
                if codegen and rel in CODEGEN_SKIP_FILES:
                    continue
                if codegen and rel.startswith("src/kernel/") and f.endswith(".cpp") and f != "kernel_init.cpp":
                    continue    # implémentations HLE : sans effet sur le code généré (les noms viennent des .inc)
                out.append((rel, os.path.join(dp, f)))
    out.sort()
    return out


def fingerprint(kind="full"):
    """Empreinte des sources du runtime (16 hexa). kind : « full » (tout ce qui entre dans libruntime et runtime) ou
    « codegen » (ce qui change la sortie de runtime codegen). Copie empaquetée : valeurs de out/runtime/stage."""
    if packaged():
        st = stamp()
        if not st:
            raise RuntimeError(f"runtime précompilé absent ({STAGE})")
        return st["codegen" if kind == "codegen" else "fingerprint"]
    codegen = kind == "codegen"
    h = hashlib.sha256()
    h.update(f"layout {LAYOUT_REV} {kind}\n".encode())
    for rel, p in _files(codegen):
        with open(p, "rb") as f:
            h.update(rel.encode() + b"\0" + hashlib.sha256(f.read()).digest())
    for rel, head in sorted(_submodules().items()):
        if codegen and rel.split("/")[-1] in CODEGEN_SKIP_THIRDPARTY:
            continue
        h.update(f"{rel}@{head}\n".encode())
    if not codegen:
        h.update(json.dumps(cmake_args()[:-1]).encode())
        h.update(_compiler_id().encode())
    return h.hexdigest()[:16]


_CXX_ID = None


def _compiler_id():
    global _CXX_ID
    if _CXX_ID is None:
        try:
            _CXX_ID = subprocess.run([compiler(), "--version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     text=True).stdout.splitlines()[0]
        except (OSError, IndexError):
            _CXX_ID = "?"
    return _CXX_ID


def stamp():
    try:
        with open(STAMP) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def products_ok():
    return all(os.path.exists(p) for p in (runtime(), library(), package_dir()))


def runtime():
    return os.path.join(STAGE, "bin", "runtime")


def lib_dir():
    return os.path.join(STAGE, "lib")


def library():
    return os.path.join(lib_dir(), "libruntime.so")


def package_dir():
    return os.path.join(lib_dir(), "cmake", "runtime")


def export_table(lib):
    """Table d'exports du noyau (lib = xam, xboxkrnl...) : présente aussi dans la copie empaquetée."""
    return os.path.join(SRC, "src", "kernel", lib, "export_table.inc")


def status():
    """(état, détail) : « à jour », « à reconstruire » ou « absent »."""
    st = stamp()
    if packaged():
        return ("à jour" if st and products_ok() else "absent"), "copie empaquetée (pas de sources)"
    if not st or not products_ok():
        return "absent", f"aucun runtime construit dans {STAGE}"
    fp = fingerprint()
    if st.get("fingerprint") != fp:
        return "à reconstruire", f"sources modifiées (empreinte {st.get('fingerprint')} -> {fp})"
    return "à jour", f"empreinte {fp}"


def _check_submodules():
    missing = [rel for rel, head in _submodules().items() if head == "absent"]
    if missing:
        raise RuntimeError("sous-modules du runtime non initialisés (" + ", ".join(missing[:4]) +
                           (" ..." if len(missing) > 4 else "") + ") : git submodule update --init --recursive")


def _run(cmd, logf, quiet):
    log(" ".join(cmd), quiet)
    with open(logf, "a") as lf:
        lf.write(f"\n$ {' '.join(cmd)}\n")
        lf.flush()
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        tail = []
        for line in p.stdout:
            lf.write(line)
            tail = (tail + [line])[-40:]
            if not quiet and (line.startswith("[") or "error:" in line or "FAILED" in line or "CMake Error" in line):
                sys.stderr.write("\r" + line.rstrip()[:150].ljust(150) if line.startswith("[") else line)
                sys.stderr.flush()
        rc = p.wait()
    if not quiet:
        sys.stderr.write("\n")
    if rc:
        raise RuntimeError(f"échec ({rc}) : {' '.join(cmd[:4])} ... ; journal {logf}\n" + "".join(tail[-20:]))


def ensure(force=False, quiet=False):
    """Runtime à jour dans out/runtime/stage : reconstruit (incrémental, Ninja) si l'empreinte des sources a changé.
    Renvoie le dossier stage. Verrou : plusieurs consommateurs (configure d'un Dashboard, recipe_build) peuvent appeler en même temps."""
    if packaged():
        if not (stamp() and products_ok()):
            raise RuntimeError(f"runtime précompilé absent ou incomplet : {STAGE}")
        return STAGE
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, ".lock"), "w") as lk:
        fcntl.flock(lk, fcntl.LOCK_EX)
        fp = fingerprint()
        st = stamp()
        if not force and st and st.get("fingerprint") == fp and products_ok():
            return STAGE
        _check_submodules()
        why = "construction forcée" if force else ("première construction" if not st else
                                                   f"sources modifiées ({st.get('fingerprint')} -> {fp})")
        log(f"construction du runtime : {why} ; journal out/runtime/build.log", quiet)
        t0 = time.time()
        logf = os.path.join(OUT, "build.log")
        open(logf, "w").close()
        args = cmake_args()
        args_file = os.path.join(BUILD, "xd_cmake_args.json")
        old = None
        try:
            old = json.load(open(args_file))
        except (OSError, ValueError):
            pass
        if old != args or not os.path.isfile(os.path.join(BUILD, "build.ninja")):
            if old is not None and [a for a in old if "_COMPILER=" in a] != [a for a in args if "_COMPILER=" in a]:
                shutil.rmtree(BUILD, ignore_errors=True)    # compilateur changé : arbre neuf (CMake refuse de le changer en place)
            _run(["cmake", "-S", SRC, "-B", BUILD] + args, logf, quiet)
            json.dump(args, open(args_file, "w"))
        _run(["cmake", "--build", BUILD], logf, quiet)
        _run(["cmake", "--install", BUILD], logf, quiet)
        if not products_ok():
            raise RuntimeError(f"construction terminée mais produits absents dans {STAGE}")
        info = {"fingerprint": fp, "codegen": fingerprint("codegen"), "compiler": _compiler_id(),
                "built": time.strftime("%Y-%m-%dT%H:%M:%S"), "seconds": round(time.time() - t0)}
        tmp = STAMP + ".tmp"
        with open(tmp, "w") as f:
            json.dump(info, f, indent=1)
        os.replace(tmp, STAMP)
        log(f"runtime à jour ({fp}) en {info['seconds']} s", quiet)
    return STAGE


def test(quiet=False):
    """Tests catch2 du runtime (RUNTIME_BUILD_TESTS) dans un arbre séparé : out/runtime/tests."""
    if packaged():
        raise RuntimeError("tests impossibles dans une copie empaquetée")
    if not os.path.exists(os.path.join(SRC, "thirdparty", "catch2", ".git")):
        if sous_modules.initialise("runtime/thirdparty/catch2"):
            raise RuntimeError("initialisation de catch2 impossible : python3 tools/sous_modules.py --avec catch2")
    _check_submodules()
    tdir = os.path.join(OUT, "tests")
    logf = os.path.join(OUT, "tests.log")
    open(logf, "w").close()
    args = [a for a in cmake_args() if not a.startswith("-DCMAKE_INSTALL_PREFIX")] + ["-DRUNTIME_BUILD_TESTS=ON"]
    if not os.path.isfile(os.path.join(tdir, "build.ninja")):
        _run(["cmake", "-S", SRC, "-B", tdir] + args, logf, quiet)
    _run(["cmake", "--build", tdir], logf, quiet)
    r = subprocess.run(["ctest", "--test-dir", tdir, "--output-on-failure", "-j", str(os.cpu_count() or 4)])
    return r.returncode


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("ensure", help="construire le runtime si ses sources ont changé")
    e.add_argument("--force", action="store_true")
    e.add_argument("-q", "--quiet", action="store_true")
    e.add_argument("--print-stage", action="store_true", help="écrire le dossier stage sur la sortie standard")
    sub.add_parser("status")
    f = sub.add_parser("fingerprint")
    f.add_argument("--codegen", action="store_true")
    p = sub.add_parser("path")
    p.add_argument("what", nargs="?", default="stage", choices=["stage", "runtime", "lib", "package"])
    r = sub.add_parser("runtime")
    r.add_argument("args", nargs=argparse.REMAINDER)
    sub.add_parser("test")
    a = ap.parse_args()
    try:
        if a.cmd == "ensure":
            d = ensure(force=a.force, quiet=a.quiet)
            if a.print_stage:
                print(d)
        elif a.cmd == "status":
            s, detail = status()
            print(f"{s} : {detail}")
            return 0 if s == "à jour" else 1
        elif a.cmd == "fingerprint":
            print(fingerprint("codegen" if a.codegen else "full"))
        elif a.cmd == "path":
            print({"stage": STAGE, "runtime": runtime(), "lib": lib_dir(), "package": package_dir()}[a.what])
        elif a.cmd == "runtime":
            ensure(quiet=True)
            os.execv(runtime(), [runtime()] + a.args)
        elif a.cmd == "test":
            return test()
    except RuntimeError as ex:
        print(f"[runtime] ERREUR : {ex}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
