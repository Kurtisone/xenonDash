#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Shaders du rendu natif des Dashboards (native_gpu/, profil 13604) : nommage par cle de microcode et boucle « jouer -> reconstruire ».

La facade (front_profile.cpp) cherche le SPIR-V d'un shader dans <game_data_root>/shaders/dash (ou DASH_NGPU_SHADERS) sous le nom
<cle>.spv, cle = XXH3-64 du microcode (la cle de cache de XenosRecomp avec XENOS_RECOMP_MICROCODE_KEY). Rien de ce que cet outil
produit n'est versionne (derives de microcode Microsoft).

Outils externes : xxhsum (XXH3 ; $XD_XXHSUM, sinon xxhsum du PATH) ; XenosRecomp (racine : $XD_XENOSRECOMP, sinon
ngpu_core/translator/, comme tools/recipe_build.py) avec son dxc-linux.

  dash_shaders.py extract <image.pe> <dossier>        conteneurs 0x102A11xx de l'image -> <dossier>/<adresse>_<VS|PS>.bin
  dash_shaders.py translate <dossier_bin> <sortie> [racine XenosRecomp]   XenosRecomp + dxc puis <cle>.spv (progression sur stdout)
  dash_shaders.py keys <dossier_bin> <dossier_spv_batch> <sortie>         renomme ui_<adresse>_<VS|PS>.spv en <cle>.spv
  dash_shaders.py missing <dossier_manques> <sortie> [racine XenosRecomp]  traduit les conteneurs ecrits par la facade
                                                       (DASH_NGPU_MISSING=<dossier>, fichiers <cle>_<VS|PS>.bin) et les ajoute a <sortie>
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor, as_completed

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def xxhsum_bin():
    """xxhsum : $XD_XXHSUM, sinon le PATH (l'AppImage embarque le sien et définit XD_XXHSUM)."""
    b = os.environ.get("XD_XXHSUM") or shutil.which("xxhsum")
    if not b:
        raise RuntimeError("xxhsum introuvable (paquet xxhash, ou XD_XXHSUM=<chemin>)")
    return b


def xenos_root():
    """Racine de XenosRecomp : dérivée de XD_XENOSRECOMP (le binaire, comme tools/recipe_build.py), sinon ngpu_core/translator/."""
    x = os.environ.get("XD_XENOSRECOMP")
    if x:
        return os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(x))))
    return os.path.join(ROOT, "ngpu_core", "translator")


def xenos_missing(root):
    """Fichiers de XenosRecomp absents sous `root` (liste vide si tout est là)."""
    need = ["build/XenosRecomp/XenosRecomp", "thirdparty/dxc-bin/bin/x64/dxc-linux", "XenosRecomp/shader_common.h"]
    return [n for n in need if not os.path.exists(os.path.join(root, n))]


# Sortie de xxhsum selon la version : « XXH3_<hex>  fichier » (<= 0.8.1) ou « XXH3 (fichier) = <hex> » (>= 0.8.2).
_XXH3_RE = re.compile(r"XXH3_([0-9a-fA-F]{16})|=\s*([0-9a-fA-F]{16})")


def xxh3(data):
    with tempfile.NamedTemporaryFile() as f:
        f.write(data)
        f.flush()
        out = subprocess.run([xxhsum_bin(), "-H3", f.name], capture_output=True, text=True, check=True).stdout
    m = _XXH3_RE.search(out)
    if not m:
        raise RuntimeError(f"sortie de xxhsum illisible : {out!r}")
    return int(m.group(1) or m.group(2), 16)


def microcode_key(container):
    """XXH3-64 du microcode d'un conteneur (partie virtuelle puis physique) ; None si ce n'est pas un conteneur."""
    if len(container) < 0x30 or struct.unpack(">I", container[:4])[0] & 0xFFFFFFEE != 0x102A1100:  # 0x102A1100/01 ; 0x102A1110/11 (dashnui.xex)
        return None
    vsize = struct.unpack(">I", container[4:8])[0]
    shader = struct.unpack(">I", container[0x18:0x1C])[0]
    offset, size = struct.unpack(">II", container[shader:shader + 8])
    return xxh3(container[vsize + offset:vsize + offset + size])


def extract(image, out):
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import d3d_match as m
    img = m.Image(image)
    d = img.data
    os.makedirs(out, exist_ok=True)
    n = 0
    o = -1
    while (o := d.find(b"\x10\x2a\x11", o + 1, len(d) - 0x2D)) >= 0:  # toute adresse : BiometricSetup.xex en range 5 à des adresses impaires
        if d[o + 3] & 0xEE != 0:  # 0x00/0x01 (dash.xex, dashnui.xex) et 0x10/0x11 (dashnui.xex)
            continue
        magic = d[o + 3]
        vsize, psize = struct.unpack(">II", d[o + 4:o + 12])
        if not 0x30 <= vsize < 0x10000 or not 0 < psize < 0x80000 or o + vsize + psize > len(d):
            continue
        shader = struct.unpack(">I", d[o + 0x18:o + 0x1C])[0]
        if shader >= vsize:
            continue
        kind = "VS" if magic & 1 else "PS"  # le bit 0 distingue vertex et pixel shader dans les deux variantes
        blob = bytearray(d[o:o + vsize + psize])
        blob[3] &= 1  # 0x102A1110/11 (dashnui.xex) -> 0x102A1100/01 : XenosRecomp ne connait que ces deux marques ; le reste de l'en-tete est identique
        with open(os.path.join(out, f"{img.base + o:08X}_{kind}.bin"), "wb") as f:
            f.write(blob)
        n += 1
    print(f"{n} conteneurs -> {out}", flush=True)
    return n


def _sha1(chemin):
    """Empreinte d'un fichier ; vide s'il n'existe pas."""
    try:
        with open(chemin, "rb") as f:
            return hashlib.sha1(f.read()).hexdigest()
    except OSError:
        return ""


def _lit_memo(chemin):
    """{nom: (empreinte, étape, cause)} ; étape vide = traduit. Une ligne JSON par résultat, la dernière l'emporte ; une ligne
    coupée par un arrêt est ignorée."""
    memo = {}
    try:
        with open(chemin, encoding="utf-8") as f:
            for ligne in f:
                try:
                    nom, empreinte, etape, cause = json.loads(ligne)
                except ValueError:
                    continue
                memo[nom] = (empreinte, etape, cause)
    except OSError:
        pass
    return memo


def batch(src, out, root, text_fix=None, log=None, ngpu=False):
    """XenosRecomp puis dxc sur chaque <src>/ui/*.bin -> <out>/ui_<nom>.spv (comme tools/xenos_batch.py, avec progression), plusieurs
    shaders à la fois (XENOS_RECOMP_THREADS, défaut : cœurs - 1, 8 au plus).
    `text_fix(hlsl) -> hlsl` : retouche facultative du HLSL produit ; `ngpu` : XENOS_RECOMP_NGPU.
    Reprise : <out>/memo.jsonl consigne chaque résultat avec l'empreinte de ce qui l'a produit (conteneur, XenosRecomp, en-tête HLSL,
    mode). Même empreinte : .spv gardé, ou échec rappelé sans nouvel essai ; sinon le .spv présent vient d'un autre outil ou d'un autre
    mode et il est refait (les dates ne le disaient pas : le VS CE950F3EB8C7788D gardait sa traduction sans export mémoire).
    Renvoie la liste des échecs (nom, étape, cause)."""
    X = f"{root}/build/XenosRecomp/XenosRecomp"
    DXC = f"{root}/thirdparty/dxc-bin/bin/x64/dxc-linux"
    INC = f"{root}/XenosRecomp/shader_common.h"
    libs = [p for p in (f"{root}/build/XenosRecomp", f"{root}/thirdparty/dxc-bin/lib/x64") if os.path.isdir(p)]
    env = dict(os.environ, LD_LIBRARY_PATH=":".join(libs + [os.environ.get("LD_LIBRARY_PATH", "")]).rstrip(":"))
    if ngpu:
        env["XENOS_RECOMP_NGPU"] = "1"
    os.makedirs(out, exist_ok=True)

    def traduit(name):
        """(étape en échec, cause) ; étape vide = <out>/ui_<name>.spv écrit."""
        h, o = f"{out}/ui_{name}.hlsl", f"{out}/ui_{name}.spv"
        for vieux in (h, o):
            if os.path.exists(vieux):
                os.remove(vieux)
        try:
            r = subprocess.run([X, os.path.join(src, "ui", name + ".bin"), h, INC], capture_output=True, text=True, env=env, timeout=60)
            if r.returncode != 0 or not os.path.exists(h):
                return "recomp", (r.stderr.strip().splitlines() or [f"code {r.returncode}"])[-1][:160]
            if text_fix:
                with open(h) as fh:
                    text = text_fix(fh.read())
                with open(h, "w") as fh:
                    fh.write(text)
            sm = "6_2" if ngpu else "6_0"  # 16 bits : modele >= 6.2
            t = ("ps_" if name.endswith("PS") else "vs_") + sm
            args = [DXC, "-T", t, "-HV", "2021", "-all-resources-bound", "-spirv", "-fvk-use-dx-layout", "-Qstrip_debug"]
            if t.startswith("vs_"):
                args.append("-fvk-invert-y")
            if ngpu:  # export memoire d'elements 16 bits sans lecture-modification-ecriture (shader_common.h, __HLSL_ENABLE_16_BIT)
                args.append("-enable-16bit-types")
            r = subprocess.run(args + [h, "-Fo", o], capture_output=True, text=True, env=env, timeout=300)
            if r.returncode != 0 or not os.path.exists(o):
                errs = [l for l in r.stderr.splitlines() if "error" in l]
                return "dxc", (errs[0] if errs else r.stderr.strip())[:160]
        except subprocess.TimeoutExpired:
            return "timeout", ""
        return "", ""

    names = sorted(f[:-4] for f in os.listdir(os.path.join(src, "ui")) if f.endswith(".bin"))
    memo_f = f"{out}/memo.jsonl"
    memo = _lit_memo(memo_f)
    outil = f"{_sha1(X)}|{_sha1(INC)}|{int(ngpu)}"
    fails, a_faire = [], {}
    for name in names:
        empreinte = _sha1(os.path.join(src, "ui", name + ".bin")) + "|" + outil
        connue, etape, cause = memo.get(name, ("", "", ""))
        if connue != empreinte or not (etape or os.path.exists(f"{out}/ui_{name}.spv")):
            a_faire[name] = empreinte
        elif etape:
            fails.append((name, etape, cause))
    fils = int(os.environ.get("XENOS_RECOMP_THREADS") or 0) or min(8, max(1, (os.cpu_count() or 2) - 1))
    with ThreadPoolExecutor(fils) as ex:
        taches = {ex.submit(traduit, name): name for name in a_faire}
        try:
            for i, tache in enumerate(as_completed(taches), len(names) - len(taches) + 1):
                name, (etape, cause) = taches[tache], tache.result()
                if etape:
                    fails.append((name, etape, cause))
                with open(memo_f, "a", encoding="utf-8") as fh:     # au fil de l'eau : une génération coupée reprend là où elle en était
                    fh.write("\n" + json.dumps([name, a_faire[name], etape, cause]))   # saut de ligne d'abord : il clôt une ligne coupée
                if i % 10 == 0 or i == len(names):
                    (log or (lambda m: print(f"[shaders] {m}", flush=True)))(f"traduction {i}/{len(names)} ({len(fails)} échec(s))")
        except BaseException:
            ex.shutdown(cancel_futures=True)    # arrêt demandé ou erreur : seuls les shaders en cours se terminent
            raise
    return sorted(fails)


def keys(bindir, spvdir, out):
    """Renomme les <adresse>_<VS|PS>.bin traduits en <cle>.spv. Renvoie (nombre, noms non traduits)."""
    os.makedirs(out, exist_ok=True)
    done, untranslated = 0, []
    for name in sorted(os.listdir(bindir)):
        if not name.endswith(".bin"):
            continue
        spv = os.path.join(spvdir, "ui_" + name[:-4] + ".spv")
        if not os.path.isfile(spv):
            untranslated.append(name[:-4])
            continue
        with open(os.path.join(bindir, name), "rb") as f:
            key = microcode_key(f.read())
        if key is not None:
            shutil.copyfile(spv, os.path.join(out, f"{key:016X}.spv"))
            done += 1
        else:
            untranslated.append(name[:-4])
    return done, untranslated


def dossiers_travail(out):
    """Dossiers de travail de translate() à côté de `out` : (entrées, sorties) du mode normal, puis du mode NGPU."""
    base = os.path.abspath(out).rstrip("/") + ".travail"
    return [base, base + "-out", base + "-ngpu", base + "-ngpu-out"]


def translate(bindir, out, root, text_fix=None, log=print, ngpu=False):
    """Traduit tous les .bin de `bindir` vers <out>/<cle>.spv. Renvoie (nombre, échecs)."""
    # répertoire de travail stable (à côté de `out`) : un relancement reprend où il s'était arrêté (voir batch)
    tmp, tmp_out = dossiers_travail(out)[2:] if ngpu else dossiers_travail(out)[:2]
    os.makedirs(os.path.join(tmp, "ui"), exist_ok=True)
    voulus = set()
    for name in os.listdir(bindir):
        if name.endswith(".bin"):
            voulus.add(name)
            dst = os.path.join(tmp, "ui", name)
            if _sha1(dst) != _sha1(os.path.join(bindir, name)):
                shutil.copyfile(os.path.join(bindir, name), dst)
    for name in os.listdir(os.path.join(tmp, "ui")):
        if name.endswith(".bin") and name not in voulus:
            os.remove(os.path.join(tmp, "ui", name))
    fails = batch(tmp, tmp_out, root, text_fix, log, ngpu)
    done, untranslated = keys(os.path.join(tmp, "ui"), tmp_out, out)
    print(f"{done} shaders nommes par cle -> {out} ({len(untranslated)} non traduit(s))", flush=True)
    deja = {n for n, _, _ in fails}
    return done, fails + [(n, "absent", "") for n in untranslated if n not in deja]


def missing(mdir, out, root):
    """<cle>_<VS|PS>.bin ecrits par la facade -> <cle>.spv dans `out`."""
    tmp = tempfile.mkdtemp(prefix="dashmiss-")
    try:
        os.makedirs(os.path.join(tmp, "ui"))
        for name in os.listdir(mdir):
            m = re.match(r"([0-9A-F]{16})_(VS|PS)\.bin$", name)
            if m:
                shutil.copyfile(os.path.join(mdir, name), os.path.join(tmp, "ui", f"{m.group(1)}_{m.group(2)}.bin"))
        batch(tmp, tmp + "-out", root)
        os.makedirs(out, exist_ok=True)
        for name in os.listdir(os.path.join(tmp, "ui")):
            spv = os.path.join(tmp + "-out", "ui_" + name[:-4] + ".spv")
            if os.path.isfile(spv):
                shutil.copyfile(spv, os.path.join(out, name.split("_")[0] + ".spv"))
                print("ajoute", name.split("_")[0], flush=True)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
        shutil.rmtree(tmp + "-out", ignore_errors=True)


def main():
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == "extract":
        extract(a[1], a[2])
    elif len(a) >= 3 and a[0] == "translate":
        translate(a[1], a[2], a[3] if len(a) > 3 else xenos_root())
    elif len(a) == 4 and a[0] == "keys":
        print(keys(a[1], a[2], a[3]))
    elif len(a) >= 3 and a[0] == "missing":
        missing(a[1], a[2], a[3] if len(a) > 3 else xenos_root())
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
