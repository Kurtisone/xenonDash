# SPDX-License-Identifier: GPL-3.0-or-later
"""Base commune des jeux recompilés : les bibliothèques identiques d'un jeu à l'autre n'occupent le disque qu'une fois.

Magasin `<données>/common/<SHA-256>-<nom>` ; le fichier de `bin/` d'un jeu est un lien physique vers son entrée (même dossier en
apparence : `$ORIGIN`, `dlopen` à côté de l'exécutable et jeu lancé sans l'AppImage inchangés). Une entrée sans autre lien
n'est plus employée par aucun jeu : `prune`.

⚠ Un fichier partagé ne se modifie jamais sur place : `bin/` est supprimé puis recopié à chaque construction, et les retouches
ELF (`glibc_compat.py`) précèdent `share_libs`.
"""
import hashlib
import os

STORE = "common"
# fichiers de bin/ indépendants du jeu (l'exécutable et son .toml restent propres au jeu)
SHARED_NAMES = ("XenosRecomp", "shader_common.h")


def is_shared(name):
    return name in SHARED_NAMES or name.endswith(".so") or ".so." in name


def _digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    # le mode compte : deux liens d'un même fichier le partagent
    h.update(oct(os.stat(path).st_mode & 0o777).encode())
    return h.hexdigest()[:24]


def _share(path, store):
    """Remplace `path` par un lien vers l'entrée de son contenu (créée depuis lui au besoin). Octets économisés."""
    entry = os.path.join(store, f"{_digest(path)}-{os.path.basename(path)}")
    try:
        os.link(path, entry)      # premier jeu à l'apporter : l'entrée est ce fichier même, sans copie
        return 0
    except FileExistsError:
        pass
    if os.path.samefile(entry, path) or os.path.getsize(entry) != os.path.getsize(path):
        return 0
    tmp = f"{path}.lien-{os.getpid()}"
    os.link(entry, tmp)
    os.replace(tmp, path)
    return os.path.getsize(path)


def share_libs(home, bin_dir):
    """Partage les bibliothèques de `bin_dir`. Un échec (système de fichiers sans liens physiques) laisse la copie en place.
    Rend (fichiers partagés, octets que ce jeu n'ajoute pas au disque)."""
    store = os.path.join(home, STORE)
    n = saved = 0
    try:
        os.makedirs(store, exist_ok=True)
        names = sorted(os.listdir(bin_dir))
    except OSError:
        return 0, 0
    for name in names:
        path = os.path.join(bin_dir, name)
        if not is_shared(name) or os.path.islink(path) or not os.path.isfile(path):
            continue
        try:
            saved += _share(path, store)
            n += 1
        except OSError:
            pass
    return n, saved


def prune(home):
    """Supprime les entrées qu'aucun jeu n'emploie plus. Rend les octets libérés."""
    store = os.path.join(home, STORE)
    freed = 0
    try:
        names = os.listdir(store)
    except OSError:
        return 0
    for name in names:
        path = os.path.join(store, name)
        try:
            st = os.lstat(path)
            if st.st_nlink == 1:
                os.remove(path)
                freed += st.st_size
        except OSError:
            pass
    return freed
