#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""`project/` d'un jeu construit (C++ généré, objets) : jouer n'en a pas besoin (`bin/` suffit), les reconstructions si.
Il est rangé en une archive après une construction réussie et déballé avant la suivante. Les dates sont rendues à la
nanoseconde : ninja ne recompile rien, il refait seulement l'édition de liens (l'exécutable, en double avec `bin/`, n'est
pas archivé)."""
import gzip
import os
import shutil
import tarfile
import zlib

ARCHIVE = "project.tar.gz"
DATE = "XD.mtime_ns"


def archive(cache):
    """Chemin de l'archive du cache, ou None."""
    path = os.path.join(cache, ARCHIVE)
    return path if os.path.isfile(path) else None


def _size(root):
    return sum(os.lstat(os.path.join(d, f)).st_size for d, _, files in os.walk(root) for f in files)


def pack(cache, exe):
    """Range `project/`. Rend (octets avant, octets de l'archive), ou None sans dossier. Un échec (disque plein) lève
    OSError et laisse le dossier en place."""
    project = os.path.join(cache, "project")
    if not os.path.isdir(project):
        return None
    before = _size(project)
    build = "project/out/build/"
    path = os.path.join(cache, ARCHIVE)
    tmp = path + ".tmp"

    def keep(info):
        name = info.name
        if name.startswith(build) and "/" not in name[len(build):] and (name[len(build):] == exe or ".so" in name[len(build):]):
            return None     # produits de l'édition de liens : ninja les refait
        info.pax_headers = {DATE: str(os.lstat(os.path.join(cache, name)).st_mtime_ns)}
        return info

    try:
        with tarfile.open(tmp, "w:gz", compresslevel=1, format=tarfile.PAX_FORMAT) as tar:
            tar.add(project, "project", filter=keep)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)
    old = os.path.join(cache, "project.tmp")
    shutil.rmtree(old, ignore_errors=True)
    os.rename(project, old)     # `project/` n'est jamais à moitié effacé (cf. unpack)
    shutil.rmtree(old)
    return before, os.path.getsize(path)


def _extract(path, dest, prefix):
    """Extrait les membres sous `prefix` de l'archive dans `dest`, dates comprises."""
    with tarfile.open(path, "r:gz") as tar:
        members = [m for m in tar.getmembers() if m.name == prefix or m.name.startswith(prefix + "/")]
        safe = {"filter": "data"} if hasattr(tarfile, "data_filter") else {}
        tar.extractall(dest, members=members, **safe)
    for m in reversed(members):     # contenu avant dossier : écrire dans un dossier change sa date
        ns = m.pax_headers.get(DATE)
        if ns and not m.issym():
            os.utime(os.path.join(dest, m.name), ns=(int(ns), int(ns)))


def unpack(cache):
    """Rétablit `project/` depuis l'archive. Un `project/` présent l'emporte : créé et retiré par renommage seulement, il est
    complet, et au moins aussi récent (rangement ou déballage interrompu, reconstruction par une version sans rangement).
    Rend True si quelque chose a été déballé. Une archive illisible est jetée : la construction repart de zéro."""
    path = archive(cache)
    if not path:
        return False
    project = os.path.join(cache, "project")
    if os.path.isdir(project):
        os.remove(path)
        return False
    tmp = os.path.join(cache, "project.tmp")
    shutil.rmtree(tmp, ignore_errors=True)
    try:
        _extract(path, tmp, "project")
    except (tarfile.TarError, EOFError, zlib.error, gzip.BadGzipFile):
        shutil.rmtree(tmp, ignore_errors=True)
        os.remove(path)
        return False
    os.rename(os.path.join(tmp, "project"), project)
    shutil.rmtree(tmp, ignore_errors=True)
    os.remove(path)
    return True


def generated(cache, dest):
    """Code généré d'un cache rangé, extrait sous `dest` (le cache n'est pas modifié) et réutilisé tant que l'archive ne
    change pas. Rend le dossier des `*_init.cpp`, ou None."""
    path = archive(cache)
    if not path:
        return None
    mark = os.path.join(dest, ".archive")
    stamp = str(os.stat(path).st_mtime_ns)
    try:
        with open(mark) as f:
            fresh = f.read() == stamp
    except OSError:
        fresh = False
    if not fresh:
        shutil.rmtree(dest, ignore_errors=True)
        os.makedirs(dest)
        _extract(path, dest, "project/generated")
        with open(mark, "w") as f:
            f.write(stamp)
    for d, _, files in os.walk(os.path.join(dest, "project", "generated")):
        if any(f.endswith("_init.cpp") for f in files):
            return d
    return None
