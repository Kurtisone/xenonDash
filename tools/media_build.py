#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Construit libxdmedia.so (media/xdmedia.c + FFmpeg complet de media/ffmpeg, LGPL, liés en statique) dans out/media/.

Tous les décodeurs et démultiplexeurs intégrés, aucun encodeur, aucun réseau. AV1 par libdav1d et assembleur x86 par
nasm quand l'hôte les a. Refait seulement si FFmpeg, les options ou les sources changent.

    python3 tools/media_build.py [--dest DOSSIER] [-j N]
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

RACINE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = os.path.join(RACINE, "media")
FFMPEG = os.path.join(SOURCES, "ffmpeg")
SORTIE = os.path.join(RACINE, "out", "media")
BIBLIOTHEQUE = os.path.join(SORTIE, "libxdmedia.so")
ARCHIVES = ("libavformat", "libavcodec", "libswscale", "libswresample", "libavutil")


def a_dav1d():
    return shutil.which("pkg-config") is not None and subprocess.run(["pkg-config", "--exists", "dav1d"]).returncode == 0


def options():
    opts = ["--disable-programs", "--disable-doc", "--disable-avdevice", "--disable-avfilter", "--disable-network",
            "--disable-encoders", "--disable-muxers", "--disable-protocols", "--enable-protocol=file",
            "--disable-autodetect", "--enable-zlib", "--enable-pthreads", "--enable-pic", "--enable-static",
            "--disable-shared", "--disable-debug"]
    if a_dav1d():
        opts.append("--enable-libdav1d")
    if not shutil.which("nasm"):
        opts.append("--disable-x86asm")
    return opts


def empreinte(opts):
    h = hashlib.sha256(json.dumps(opts).encode())
    h.update(subprocess.run(["git", "-C", FFMPEG, "rev-parse", "HEAD"], capture_output=True, check=True).stdout)
    for nom in ("xdmedia.c", "xdmedia.h", "xdmedia.map"):
        with open(os.path.join(SOURCES, nom), "rb") as f:
            h.update(f.read())
    with open(os.path.abspath(__file__), "rb") as f:
        h.update(f.read())
    return h.hexdigest()


def construit(jobs):
    if not os.path.exists(os.path.join(FFMPEG, "configure")):
        sys.exit("media/ffmpeg absent : git submodule update --init --depth 1 media/ffmpeg")
    opts = options()
    marque = os.path.join(SORTIE, "empreinte")
    voulue = empreinte(opts)
    if os.path.exists(BIBLIOTHEQUE) and os.path.exists(marque) and open(marque).read() == voulue:
        print("libxdmedia à jour")
        return
    arbre = os.path.join(SORTIE, "ffmpeg")
    os.makedirs(arbre, exist_ok=True)
    reglage = os.path.join(arbre, "xd-options.json")
    if not os.path.exists(os.path.join(arbre, "config.h")) or not os.path.exists(reglage) or json.load(open(reglage)) != opts:
        subprocess.run([os.path.join(FFMPEG, "configure"), *opts], cwd=arbre, check=True)
        with open(reglage, "w") as f:
            json.dump(opts, f)
    subprocess.run(["make", f"-j{jobs}"], cwd=arbre, check=True)
    externes = ["-lz", "-lm", "-lpthread"] + (["-ldav1d"] if a_dav1d() else [])
    subprocess.run([os.environ.get("CC", "cc"), "-shared", "-fPIC", "-O2", "-Wall", "-I", FFMPEG, "-I", arbre,
                    os.path.join(SOURCES, "xdmedia.c"), "-o", BIBLIOTHEQUE,
                    *[os.path.join(arbre, a, a + ".a") for a in ARCHIVES], *externes,
                    "-Wl,-Bsymbolic", "-Wl,--no-undefined", "-Wl,-rpath,$ORIGIN",  # libdav1d à côté (AppImage)
                    f"-Wl,--version-script={os.path.join(SOURCES, 'xdmedia.map')}"],
                   check=True)
    with open(marque, "w") as f:
        f.write(voulue)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--dest", help="dossier où copier la bibliothèque (à côté de l'exécutable)")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    construit(a.jobs)
    if a.dest:
        os.makedirs(a.dest, exist_ok=True)
        shutil.copy2(BIBLIOTHEQUE, a.dest)


if __name__ == "__main__":
    main()
