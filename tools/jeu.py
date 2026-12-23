#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Jeux recompilés, vus par un agent (`xd jeu`) : où en est la construction, pourquoi elle a échoué, ce qui manque au rendu, et une
session RADV isolée (construire, lancer, jouer, analyser une image entière).

Isolé : tout s'écrit sous `out/jeux` du dépôt (XD_JEUX pour un autre dossier) ; l'installation de l'utilisateur est lue, jamais écrite."""
import argparse
import array
import collections
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import time
import tomllib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cibles  # noqa: E402
import d3d_match  # noqa: E402
import recipe_util  # noqa: E402

RACINE = cibles.RACINE
ISOLE = cibles.ISOLE
MOTEUR = [sys.executable, os.path.join(RACINE, "tools", "recipe_build.py")]


class Refus(Exception):
    pass


# -- état ------------------------------------------------------------------------------------------------------------------------

def isole(c):
    return bool(c.cache) and os.path.abspath(c.cache).startswith(os.path.abspath(ISOLE) + os.sep)


def abrege(chemin):
    chemin = chemin or ""
    for base, nom in ((RACINE + "/", ""), (os.path.expanduser("~") + "/", "~/")):
        if chemin.startswith(base):
            return nom + chemin[len(base):]
    return chemin


def compte(motif):
    return len(glob.glob(motif))


def perime(ok):
    """Ce qui a changé depuis cette construction, d'après build.ok (mêmes comparaisons que recipe_build.Build.ok)."""
    import recipe_build as rb
    out = []
    parts = ok.get("keyparts", {})
    for nom, cle, lit in (("traducteur de shaders", "xenosrecomp", rb.xenosrecomp_id), ("runtime", "runtime", lambda: rb.runtime_id()[1])):
        try:
            if parts.get(cle) != lit():
                out.append(nom)
        except recipe_util.RecipeError:
            out.append(f"{nom} ? (non construit ici)")
    rdir = os.path.join(rb.GAMES, "_generic" if ok.get("mode") == "generic" else ok.get("title_id", ""))
    if os.path.isdir(rdir) and ok.get("recipe_rev") != rb.recipe_rev(rdir):
        out.append("recette ou noyau de rendu")
    return out


def shaders(c):
    """(traduits, manqués en jeu, manqués déjà intégrés, {refus: nombre}) d'après info.json, missing_shaders/ et la fin de shaders.log."""
    info = cibles.lit_json(os.path.join(c.cache, "shaders", "info.json"))
    manques = compte(os.path.join(os.path.dirname(c.cache), "missing_shaders", "*.bin"))
    refus = collections.Counter()
    for l in dernier_passage(os.path.join(c.cache, "shaders.log")).splitlines():
        if l.startswith("XenosRecomp : "):
            refus[re.sub(r"\b(0x)?[0-9A-F]{7,16}\b", "…", re.sub(r"\bbloc exec .*", "bloc exec hors limites)", l[14:]))] += 1
    return info.get("shaders"), manques, info.get("missing_added", 0), refus


def dernier_passage(journal):
    """Sortie de la dernière commande d'un journal cumulé (run_logged écrit « $ commande » en tête de chacune)."""
    try:
        with open(journal, encoding="utf-8", errors="replace") as f:
            return f.read().rpartition("\n$ ")[2]
    except OSError:
        return ""


def journal_de_jeu(c):
    """Dernier journal d'exécution : session isolée d'abord, sinon celui du cache (lancé par le Dashboard)."""
    faits = glob.glob(os.path.join(c.cache, "bin", "logs", "*.log")) + glob.glob(os.path.join(dossier_session(c), "dash.log"))
    return max(faits, key=os.path.getmtime) if faits else None


GPU_PERDU = re.compile(r"context is lost|CS has been (?:cancelled|rejected)|VK_ERROR_\w+|DEVICE_LOST|Not enough memory for command submission", re.I)


def bilan_journal(chemin, n=8, code=(0x82000000, 0xA0000000)):
    """(cadence, fonctions absentes, {adresse absurde: {lr}}, motifs) d'un journal de jeu, avertissements réunis par motif.

    `code` : plage du jeu. Un appel au-dehors n'est pas une fonction oubliée du codegen mais un pointeur faux : objet non construit, table
    virtuelle nulle, flottant pris pour une adresse ; `lr` désigne l'appelant à désassembler."""
    motifs, fps, absents, absurdes = collections.Counter(), None, set(), {}
    exemple = {}
    for l in lignes(chemin):
        if m := re.search(r"native_gpu: ([\d.]+) FPS", l):
            fps = float(m.group(1))
        elif m := re.search(r"Unregistered call to 0x([0-9A-Fa-f]{8})(?: \(lr=0x([0-9A-Fa-f]{8}))?", l):
            if code[0] <= int(m[1], 16) < code[1] and not int(m[1], 16) & 3:
                absents.add(m[1].upper())
            else:
                absurdes.setdefault(m[1].upper(), set()).add((m[2] or "?").upper())
        elif re.search(r"\[(warning|error|critical)\]", l) and "ALSA" not in l:
            texte = re.sub(r"^(\[[^\]]*\] ?)+", "", l.strip())
            cle = re.sub(r"0x[0-9A-Fa-f]+|\b[0-9A-Fa-f]{6,16}\b|\d+", "#", texte)
            motifs[cle] += 1
            exemple.setdefault(cle, texte[:200])
    return fps, sorted(absents), absurdes, [(k, exemple[c]) for c, k in motifs.most_common(n)]


def sante(d):
    """Lignes d'alerte d'une session : GPU perdu ou à court de mémoire (sortie du pilote), partie coupée par le garde-fou."""
    out, vus = [], collections.Counter()
    for f in ("out.log", "dash.log"):
        for l in lignes(os.path.join(d, f)):
            if m := GPU_PERDU.search(l):
                vus[m[0]] += 1
    if vus:
        out.append("⚠ GPU perdu ou à court de mémoire : " + ", ".join(f"{k} x {m}" for m, k in vus.most_common(4)) + "  (suivre : --env DASH_NGPU_MEMLOG=1)")
    out += [f"⚠ {l.strip()}" for l in lignes(os.path.join(d, "garde.txt"))]
    return out


def memoire_gpu():
    """(VRAM, GTT, GTT totale) en Mo d'après amdgpu, ou None (autre pilote)."""
    for base in sorted(glob.glob("/sys/class/drm/card*/device/mem_info_gtt_used")):
        d = os.path.dirname(base)
        try:
            return tuple(int(open(os.path.join(d, f"mem_info_{n}")).read()) >> 20 for n in ("vram_used", "gtt_used", "gtt_total"))
        except (OSError, ValueError):
            continue
    return None


def garde(session, limite, pas=1.0):
    """Processus détaché de `lance` : coupe la session si la mémoire GPU dépasse `limite` Mo (au-delà la machine entière se fige),
    puis s'arrête avec elle. Écrit la raison dans garde.txt, que `etat`, `joue` et `image` montrent."""
    st = cibles.lit_json(os.path.join(session, "radv-session.json"))
    # `rt` est propre à cette session : une suivante du même nom a un autre dossier, et son propre garde-fou
    while st and os.path.isdir(st["rt"]) and any(os.path.exists(f"/proc/{p}") for p in st["pids"]):
        g = memoire_gpu()
        if g is None:
            return 0
        if g[1] > limite:
            with open(os.path.join(session, "garde.txt"), "w", encoding="utf-8") as f:
                f.write(f"partie coupée : mémoire GPU à {g[1]} Mo, limite {limite} Mo (XD_GPU_MAX_MO pour la changer)\n")
            return sess("stop", os.path.basename(session)).returncode
        time.sleep(pas)
    return 0


def plage_code(c):
    """[début, fin[ du jeu, lue dans le code généré ; à défaut toute la zone des exécutables."""
    try:
        return cibles.plage(c) if c.gen else (0x82000000, 0xA0000000)
    except (OSError, cibles.Introuvable):
        return 0x82000000, 0xA0000000


def etape(c):
    p = cibles.lit_json(os.path.join(c.cache, "progress.json"))
    if p.get("error"):
        return f"ÉCHEC à l'étape {p.get('stage')}"
    if p.get("done"):
        return "construit" if os.path.isfile(os.path.join(c.cache, "build.ok")) else f"étapes faites jusqu'à {p.get('stage')}"
    if not p:
        return "jamais construit"
    if p.get("pid") and os.path.isdir(f"/proc/{p['pid']}"):
        return f"en cours : {p.get('stage')} {p.get('percent', 0):.0f} % ({p.get('message', '')}, {p.get('elapsed_s', 0):.0f} s)"
    return f"interrompu à l'étape {p.get('stage')}"


def liste():
    tous = cibles.jeux()
    for c in tous:
        n, manques, inclus, _ = shaders(c)
        a = cibles.lit_json(os.path.join(c.cache, "analysis.json"))
        rendu = "" if not a else "D3D" if a.get("supported") else "PM4" if a.get("pm4_supported") else "rendu refusé"
        print(f"{c.tid}  {c.nom[:34]:34}  {'isolé ' if isole(c) else 'installé'}  {etape(c)}"
              + (f", {n} shaders" if n else "") + (f", {manques - inclus} manqués à intégrer" if manques > inclus else "") + (f", {rendu}" if rendu else "")
              + ("  (ancienne clé)" if c.ancien else ""))
    sources = [p for p in sorted(glob.glob(os.path.expanduser("~/XenonDash/Games/*"))) if not os.path.basename(p).startswith(".")]
    if sources:
        print("sources : " + " | ".join(abrege(p) for p in sources))
    return 0 if tous or sources else 1


def etat(c):
    """État complet : ce qu'un agent lisait dans six fichiers. La dernière ligne est la commande suivante."""
    p = cibles.lit_json(os.path.join(c.cache, "progress.json"))
    ok = cibles.lit_json(os.path.join(c.cache, "build.ok"))
    a = cibles.lit_json(os.path.join(c.cache, "analysis.json"))
    echec = cibles.lit_json(os.path.join(c.cache, "failure.json"))
    print(f"{c.tid} {c.nom} — {'isolé' if isole(c) else 'installé'} : {etape(c)}")
    print(f"  cache {abrege(c.cache)}")
    print(f"  source {abrege(cibles.lit_json(os.path.join(c.cache, 'source.json')).get('game_dir', '?'))}")
    if ok:
        vieux = perime(ok)
        print(f"  mode {ok.get('mode')}, v{ok.get('version')}, construit {ok.get('built')}" + (f" ; périmé : {', '.join(vieux)}" if vieux else " ; à jour"))
    if a:
        faibles = [f"{r} {v}" for r, v in (a["weak"].items() if isinstance(a.get("weak"), dict) else ((x, "") for x in a.get("weak", [])))]
        verdict = "D3D natif" if a.get("supported") else "flux PM4" if a.get("pm4_supported") else "REFUSÉ"
        print(f"  rendu {verdict}, XDK {a.get('xdk')}" + (f" : {a['reason']}" if a.get("reason") else ""))
        for nom, l in (("absents", a.get("missing")), ("peu sûrs", faibles), ("facultatifs absents", a.get("optional_missing"))):
            if l:
                print(f"  rôles {nom} : {', '.join(map(str, l))}")
        bas = sorted((v["confidence"], r) for r, v in a.get("roles", {}).items() if d3d_match.MIN_CONFIDENCE <= v.get("confidence", 1) < 0.9)
        if bas:
            print("  rôles retenus de justesse : " + ", ".join(f"{r} {s:.2f}" for s, r in bas[:8]) + "  (vérifier : xd desasm "
                  + f"{c.tid} {bas[0][1]} --vs <autre jeu>:{bas[0][1]})")
    n, manques, inclus, refus = shaders(c)
    if n:
        print(f"  shaders {n} traduits" + (f", {manques} manqués en jeu dont {inclus} intégrés" if manques else ""))
    for r, k in refus.most_common(4):
        print(f"    {k} x {r}")
    if echec:
        print(f"  échec ({echec.get('when')}, étape {echec.get('stage')}) : {echec.get('message', '').splitlines()[0][:300]}")
        for l in (echec.get("errors") or echec.get("message", "").splitlines()[1:])[:10]:
            print(f"    {l[:240]}")
        if echec.get("log"):
            print(f"  journal {abrege(echec['log'])}")
    j = journal_de_jeu(c)
    if j:
        fps, absents, absurdes, motifs = bilan_journal(j, code=plage_code(c))
        print(f"  dernière partie {time.strftime('%d/%m %H:%M', time.localtime(os.path.getmtime(j)))} ({abrege(j)})" + (f" : {fps} images/s" if fps else ""))
        if absents:
            print(f"    {len(absents)} fonction(s) absente(s) : {' '.join(absents[:8])}  (déclarées au prochain lancement par le Dashboard)")
        for l in sante(os.path.dirname(j)):
            print(f"    {l}")
        if absurdes:
            lrs = sorted({x for v in absurdes.values() for x in v})
            print(f"    appels vers {len(absurdes)} adresse(s) hors du code ({' '.join(sorted(absurdes)[:6])}), appelants {' '.join(lrs[:6])}  "
                  f"(xd desasm {c.tid} {lrs[0]} --ou)")
        for k, l in motifs:
            print(f"    {k} x {l}")
    fait = bool(ok) and not echec
    if p.get("pid") and os.path.isdir(f"/proc/{p['pid']}") and not p.get("done") and not p.get("error"):
        suite = f"xd attend --pid {p['pid']}"
    elif not isole(c) or not fait or manques > inclus or (ok and perime(ok)):
        suite = f"xd jeu {c.tid} construit"
    else:
        suite = f"xd jeu {c.tid} lance"
    print(f"suite : {suite}")
    return 0


# -- construction et session ----------------------------------------------------------------------------------------------------

def dossier_session(c):
    runs = os.environ.get("XD_BANC_RUNS") or os.path.join(RACINE, "work", "banc")
    return os.path.join(runs, f"jeu-{c.tid}")


def env_isole():
    return dict(os.environ, XDG_DATA_HOME=ISOLE)


def cherche_source(nom):
    """Jeu jamais construit : fichier ou dossier donné, sinon nom approché dans ~/XenonDash/Games."""
    if os.path.exists(nom):
        return os.path.abspath(nom)
    vus = [p for p in glob.glob(os.path.expanduser("~/XenonDash/Games/*")) if nom.lower() in os.path.basename(p).lower()]
    if len(vus) != 1:
        raise Refus(f"« {nom} » : " + (f"plusieurs sources ({', '.join(map(os.path.basename, vus))})" if vus else "ni jeu connu, ni fichier, ni dossier de ~/XenonDash/Games"))
    return vus[0]


def construit(nom, options):
    """Construction dans ISOLE. Les microcodes et fonctions relevés en jeu par l'utilisateur y sont copiés une fois."""
    try:
        c = cibles.trouve(nom)
    except cibles.Introuvable:
        c = None
    if c is not None and not c.cache:
        raise Refus(f"{c.nom} n'est pas un jeu")
    source = cibles.lit_json(os.path.join(c.cache, "source.json")).get("game_dir") if c else None
    if not source or not os.path.isdir(source):
        source = cherche_source(nom)
    if c and not isole(c):
        dest = os.path.join(ISOLE, "xenondash", "games", c.tid)
        os.makedirs(dest, exist_ok=True)
        for f in ("missing_shaders", "missing_functions.toml"):
            de, vers = os.path.join(os.path.dirname(c.cache), f), os.path.join(dest, f)
            if os.path.exists(de) and not os.path.exists(vers):
                (shutil.copytree if os.path.isdir(de) else shutil.copy2)(de, vers)
    os.makedirs(ISOLE, exist_ok=True)
    journal = os.path.join(ISOLE, f"construit-{re.sub(r'[^A-Za-z0-9]+', '-', c.tid if c else nom).strip('-')}.log")
    print(f"construction de {abrege(source)} dans {abrege(ISOLE)}, journal {abrege(journal)}", flush=True)
    debut = time.time()
    with open(journal, "w", encoding="utf-8") as f:
        rc = subprocess.run(MOTEUR + ["build", source] + options, env=env_isole(), stdout=f, stderr=subprocess.STDOUT, cwd=RACINE).returncode
    print(f"code {rc} en {time.time() - debut:.0f} s")
    if rc:
        with open(journal, encoding="utf-8", errors="replace") as f:
            print("\n".join(recipe_util.log_excerpt(f.read())[0]))
    try:
        etat(cibles.trouve(c.tid if c else nom))
    except cibles.Introuvable:
        pass
    return rc


def donnees(neuf):
    """Données de XAM (profil, contenus) de la session : copie de l'instantané du banc, gardée d'un essai à l'autre (sauvegardes)."""
    import banc
    dest = os.path.join(ISOLE, "donnees")
    if neuf or not os.path.isdir(dest):
        ref = next((d for r in cibles.racines() if os.path.isdir(d := os.path.join(r, "work", "banc", "refs", cibles.VERSION, "donnees"))), None)
        if not ref:
            raise Refus("instantané de données absent (work/banc/refs/<version>/donnees, docs/banc.md)")
        shutil.rmtree(dest, ignore_errors=True)
        shutil.copytree(ref, dest, symlinks=True, copy_function=banc.copie_creuse)
    return dest


def sess(*mots, **kw):
    return subprocess.run([sys.executable, os.path.join(RACINE, "tools", "radv.py"), "sess", *mots], cwd=RACINE, **kw)


def parcours(tid):
    """(variables de `lance`, {nom: mots}) du jeu dans tools/parcours.toml."""
    with open(os.path.join(RACINE, "tools", "parcours.toml"), "rb") as f:
        p = tomllib.load(f).get(tid, {})
    return p.get("env", []), {nom: mots.split() for nom, mots in p.get("vers", {}).items()}


def developpe(tid, mots):
    """Remplace chaque `vers:<nom>` par les mots de son parcours."""
    connus = parcours(tid)[1]
    for m in mots:
        if m.startswith("vers:") and m[5:] not in connus:
            raise Refus(f"parcours « {m[5:]} » inconnu pour {tid} : {' '.join(sorted(connus)) or 'aucun'} (tools/parcours.toml)")
    return [x for m in mots for x in (connus[m[5:]] if m.startswith("vers:") else [m])]


def lance(c, env, neuf, installe):
    """Session RADV du jeu, prête pour `joue` et `image`. installe : l'exécutable de l'utilisateur (témoin « avant »), données isolées."""
    if installe:
        c = next((j for j in cibles.jeux() if j.tid == c.tid and not isole(j)), None) or c
    elif not isole(c):
        raise Refus(f"pas de construction isolée : xd jeu {c.tid} construit (ou lance --installe : exécutable installé, données isolées)")
    exe = next((p for p in glob.glob(os.path.join(c.cache, "bin", "*")) if os.access(p, os.X_OK) and os.path.isfile(p) and "." not in os.path.basename(p)), None)
    if not exe:
        raise Refus(f"exécutable absent de {abrege(c.cache)}/bin ({etape(c)})")
    d = dossier_session(c)
    opts = [f"XDG_DATA_HOME={ISOLE}", "MESA_VK_WSI_PRESENT_MODE=mailbox", "DASH_NGPU_GPUPROF=1", f"DASH_NGPU_RESOLVEDUMP_FILE={d}/image.demande",
            f"DASH_NGPU_RESOLVEDUMP_DIR={d}/image", "DASH_NGPU_RESOLVEDUMP_RAW=1", "DASH_NGPU_DRAWTEX=1000000"] + parcours(c.tid)[0] + env
    if (lib := ptracable()):
        env_lib = next((e for e in opts if e.startswith("LD_PRELOAD=")), None)      # celui de --env passe avec, pas à la place
        opts = [e for e in opts if e != env_lib] + [f"{env_lib}:{lib}" if env_lib else f"LD_PRELOAD={lib}"]
    if os.path.isdir(d) and os.path.exists(os.path.join(d, "garde.txt")):
        os.remove(os.path.join(d, "garde.txt"))
    r = sess("start", os.path.basename(d), "--data", donnees(neuf), "--jeu", exe, *[x for e in opts for x in ("--env", e)])
    if r.returncode == 0:
        g = memoire_gpu()
        if g:       # réglable : une construction du Dashboard en parallèle ne prend pas de mémoire GPU, un autre jeu si
            limite = os.environ.get("XD_GPU_MAX_MO") or str(min(6000, g[2] // 2))
            subprocess.Popen([sys.executable, os.path.abspath(__file__), "--garde", d, limite], cwd=RACINE, start_new_session=True,
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        print(f"journaux {abrege(d)}/{{dash,out}}.log ; suite : xd jeu {c.tid} joue a wait:2 shot:menu | image | fin"
              + "".join(f" ; joue vers:{n}" for n in parcours(c.tid)[1]))
    return r.returncode


def joue(c, mots, pause=0.5):
    """Mots de `radv.py sess pad`, plus : shot:<nom> (capture), image[:<nom>] (analyse), jusqua:<RE> (appuie sur A, 1,2 s entre deux
    appuis, jusqu'à ce que le motif paraisse dans les journaux ; `jusqua:<bouton>:<RE>` pour un autre bouton, 40 appuis au plus),
    vers:<nom> (suite de mots de tools/parcours.toml)."""
    import radv
    nom, d = os.path.basename(dossier_session(c)), dossier_session(c)
    attente, mots = [], developpe(c.tid, mots)
    try:        # une faute de frappe se voit avant d'avoir joué la moitié de la suite
        mots = [m if m == "image" or m.startswith(("shot:", "image:", "jusqua:")) else radv.mot_manette(m) for m in mots]
    except ValueError as e:
        raise Refus(f"joue : {e}, shot:<nom>, image[:<nom>], jusqua:[bouton:]<RE>, vers:<nom>") from None

    def vide():
        if attente:
            if sess("pad", nom, *attente, "--pause", str(pause)).returncode:
                raise Refus("manette : session arrêtée ?")
            attente.clear()
    for m in mots:
        if m.startswith("shot:"):
            vide()
            sess("shot", nom, m[5:])
        elif m == "image" or m.startswith("image:"):
            vide()
            image(c, m[6:] or "image")
        elif m.startswith("jusqua:"):
            vide()
            bouton, _, motif = m[7:].partition(":")
            if bouton not in radv.BOUTONS:
                bouton, motif = "a", m[7:]
            for i in range(40):
                if any(re.search(motif, l) for f in ("out.log", "dash.log") for l in lignes(os.path.join(d, f))):
                    print(f"motif vu après {i} appuis")
                    break
                attente += [bouton, "wait:1.2"]
                vide()
            else:
                raise Refus(f"motif « {motif} » absent après 40 appuis sur {bouton}")
        else:
            attente.append(m)
    vide()
    bilan(d)
    return 0


def bilan(d):
    """Une ligne après chaque suite : cadence, mémoire GPU, alertes. Un journal muet et une image figée se ressemblent."""
    fps = None
    for l in lignes(os.path.join(d, "dash.log")):
        if m := re.search(r"native_gpu: ([\d.]+) FPS", l):
            fps = m[1]
    g = memoire_gpu()
    print(" ; ".join([f"{fps or '?'} images/s"] + ([f"mémoire GPU {g[0] + g[1]} Mo"] if g else []) + sante(d)))


def ptracable():
    """Bibliothèque préchargée qui laisse gdb s'attacher au jeu d'essai (ptrace_scope=1 n'admet sinon que les enfants de gdb) ; None sans compilateur."""
    so = os.path.join(RACINE, "out", "xd", "ptracable.so")
    if not os.path.exists(so):
        os.makedirs(os.path.dirname(so), exist_ok=True)
        code = "#include <sys/prctl.h>\n__attribute__((constructor)) static void p(void) { prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0); }\n"
        try:
            r = subprocess.run(["cc", "-shared", "-fPIC", "-O1", "-x", "c", "-", "-o", f"{so}.{os.getpid()}"], input=code, text=True, capture_output=True)
        except OSError:
            return None
        if r.returncode:
            return None
        os.replace(f"{so}.{os.getpid()}", so)
    return so


def zones(textes):
    """« r3:8 » ou « r3+0x10:4 » (mots de 32 bits) -> [[registre, décalage, mots]] pour gdb_trace.py."""
    out = []
    for t in textes:
        x = re.fullmatch(r"(r(?:[0-9]|[12][0-9]|3[01]))(?:([+-])(0x[0-9A-Fa-f]+|\d+))?(?::(\d+))?", t)
        if not x or not 1 <= int(x[4] or 4) <= 64:
            raise Refus(f"--mem {t} : attendu r3, r3:8 ou r3+0x10:4 (64 mots au plus)")
        out.append([x[1], int(x[3] or "0", 0) * (-1 if x[2] == "-" else 1), int(x[4] or 4)])
    return out


def conditions(textes):
    """« r4=3 », « [r3]=0 », « [r3+0x10]!=0x82000000 » (mot de 32 bits) -> [[pointé, registre, décalage, égal, valeur]]."""
    out = []
    for t in textes:
        x = re.fullmatch(r"(\[?)(r(?:[0-9]|[12][0-9]|3[01])|lr)(?:([+-])(0x[0-9A-Fa-f]+|\d+))?(\]?)(!?=)(0x[0-9A-Fa-f]+|\d+)", t.replace(" ", ""))
        if not x or bool(x[1]) != bool(x[5]):
            raise Refus(f"--si {t} : attendu r4=3, [r3]=0 ou [r3+0x10]!=0x82000000")
        out.append([bool(x[1]), x[2], int(x[4] or "0", 0) * (-1 if x[3] == "-" else 1), x[6] == "=", int(x[7], 0)])
    return out


def trace(c, args):
    """Appels de fonctions du jeu en cours de partie, par gdb et sans recompiler : arguments, mémoire pointée, valeur rendue, appelant."""
    import desasm
    p = argparse.ArgumentParser(prog="xd jeu <jeu> trace", description=trace.__doc__)
    p.add_argument("quoi", nargs="+", help="adresse invitée de début de fonction, sub_X, rôle D3D, nom d'un import (NtCreateFile)")
    p.add_argument("--mem", action="append", default=[], metavar="r4:8", help="mots lus à l'entrée, relus à la sortie s'ils changent")
    p.add_argument("--si", action="append", default=[], metavar="'[r3]=0'", help="ne relève que ces appels : r4=3, [r3]=0, [r3+0x10]!=0x82000000")
    p.add_argument("--secs", type=float, default=20)
    p.add_argument("--max", type=int, default=40, help="appels relevés par fonction ; rend la main quand toutes y sont")
    p.add_argument("--joue", default="", metavar="'a wait:2'", help="mots de `joue` envoyés une fois les points posés")
    a = p.parse_args(args)
    mem, si = zones(a.mem), conditions(a.si)
    d = dossier_session(c)
    st = cibles.lit_json(os.path.join(d, "radv-session.json"))
    if not st or not os.path.exists(f"/proc/{st['pids'][-1]}"):
        raise Refus(f"aucune partie en cours : xd jeu {c.tid} lance")
    code = desasm.Code(c)
    points = []
    for q in a.quoi:
        debut = desasm.resout(code, q)[0]
        f, fin, _ = code.fonction(debut)
        if fin is not None and f != debut:
            raise Refus(f"{q} est au milieu de sub_{f:08X} : seul un début de fonction se trace")
        importe = debut in code.img.thunks
        points.append([code.noms.get(debut) or f"sub_{debut:08X}", f"__imp__{code.noms[debut]}" if importe else f"sub_{debut:08X}"])
    reglages = {"points": points, "mem": mem, "si": si, "secs": a.secs, "maxi": a.max}
    cmd = ["gdb", "-nx", "-batch", "-iex", "set debuginfod enabled off", "-iex", "set auto-solib-add off", "-iex", "set pagination off",
           "-iex", "set print thread-events off", "-p", str(st["pids"][-1]), "-ex", "handle all nostop noprint pass",
           "-ex", "handle SIGINT stop nopass", "-ex", "handle SIGTRAP stop nopass", "-ex", "sharedlibrary runtime",
           "-x", os.path.join(RACINE, "tools", "gdb_trace.py"), "-ex", "detach"]
    journal = os.path.join(d, "trace.log")
    with open(journal, "w", encoding="utf-8") as brut:
        g = subprocess.Popen(cmd, env={**os.environ, "XD_GDB_TRACE": json.dumps(reglages)}, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, errors="replace", start_new_session=True)
        jeu_de_touches, pret = None, False
        for l in g.stdout:
            brut.write(l)
            if l.startswith("@pret"):
                pret = True
                if a.joue:
                    jeu_de_touches = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--joue", c.tid, *a.joue.split()], cwd=RACINE,
                                                      stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            elif l.startswith("@"):
                print(re.sub(r"\blr=([0-9A-F]{8})", lambda m: f"lr={m[1]} {code.situe(int(m[1], 16))}", l[1:].rstrip()).strip("\n"), flush=True)
        g.wait()
        if jeu_de_touches:
            jeu_de_touches.wait()
    if not pret:
        raise Refus(f"gdb n'a pas pu s'attacher ou poser les points : {abrege(journal)}")
    bilan(d)
    return 0


def adresse_hote(texte):
    """« 82D33C58:32 » (mémoire virtuelle) ou « p:1B8B2000:0x100 » (physique, celle des textures) -> (décalage dans l'arène, octets)."""
    x = re.fullmatch(r"(p:)?(?:0x)?([0-9A-Fa-f]{1,8})(?::(0x[0-9A-Fa-f]+|\d+))?", texte)
    if not x or (x[1] and int(x[2], 16) >= 0x20000000):
        raise Refus(f"{texte} : attendu 82D33C58, 82D33C58:32 (octets) ou p:1B8B2000 (adresse physique, sous 20000000)")
    return int(x[2], 16) + (1 << 32 if x[1] else 0), int(x[3] or "64", 0)


def vide_mots(adresse, d):
    """Lignes de 4 mots gros-boutiens et texte ; les lignes identiques à la précédente sont comptées, pas répétées."""
    out, avant, pareilles = [], None, 0
    for i in range(0, len(d), 16):
        b = d[i:i + 16]
        if b == avant and i + 16 < len(d):
            pareilles += 1
            continue
        if pareilles:
            out.append(f"         … {pareilles} lignes identiques")
        avant, pareilles = b, 0
        out.append(f"{adresse + i:08X} " + " ".join(b[k:k + 4].hex().upper() for k in range(0, len(b), 4)) + "  "
                   + "".join(chr(o) if 32 <= o < 127 else "." for o in b))
    return out


def memoire(c, args):
    """Mémoire du jeu en marche, sans l'arrêter : mots, texte, statistiques, image d'une texture linéaire, changement dans le temps."""
    import framecmp
    p = argparse.ArgumentParser(prog="xd jeu <jeu> memoire", description=memoire.__doc__)
    p.add_argument("zones", nargs="+", help="82D33C58:32 (adresse hexadécimale, octets) ; p:1B8B2000:64 = adresse physique (textures, tampons)")
    p.add_argument("--image", metavar="LxH[:pas[:octets]]", help="PNG en gris (1 octet par pixel) ou couleur (4 : A R V B) ; pas en pixels ; ✗ textures en tuiles")
    p.add_argument("--apres", type=float, default=0, metavar="S", help="relit après S secondes et dit combien d'octets ont changé")
    a = p.parse_args(args)
    geo = None
    if a.image:
        x = re.fullmatch(r"(\d+)x(\d+)(?::(\d+)(?::([14]))?)?", a.image)
        if not x:
            raise Refus(f"--image {a.image} : attendu 1280x720, 640x360:768 ou 1280x720:1280:4")
        geo = int(x[1]), int(x[2]), int(x[3] or x[1]), int(x[4] or 1)
    zs = [(z, *adresse_hote(z)) for z in a.zones]
    d = dossier_session(c)
    st = cibles.lit_json(os.path.join(d, "radv-session.json"))
    if not st or not os.path.exists(f"/proc/{st['pids'][-1]}"):
        raise Refus(f"aucune partie en cours : xd jeu {c.tid} lance")
    base = next((int(m[1], 16) for l in lignes(os.path.join(d, "dash.log")) if (m := re.search(r"virtual base 0x([0-9A-F]+)", l))), 1 << 32)
    with open(f"/proc/{st['pids'][-1]}/mem", "rb", buffering=0) as f:
        def lit(o, n):
            try:
                f.seek(base + o)
                r = f.read(n)
            except OSError as e:
                raise Refus(f"{o & 0xFFFFFFFF:08X} illisible ({e.strerror}) : adresse non allouée ?") from e
            while len(r) < n and (suite := f.read(n - len(r))):
                r += suite
            return r
        n_img = geo[2] * geo[1] * geo[3] if geo else 0
        avant = [lit(o, max(n, n_img)) for _, o, n in zs]
        time.sleep(a.apres)
        apres = [lit(o, len(b)) for (_, o, _), b in zip(zs, avant)] if a.apres else avant
    for (z, o, n), b, b2 in zip(zs, avant, apres):
        note = f" ; {sum(x != y for x, y in zip(b, b2))} octets changés en {a.apres:g} s" if a.apres else ""
        print(f"{z} : {len(b)} octets, min {min(b)} max {max(b)} moyenne {sum(b) / len(b):.1f}, {len(set(b))} valeurs{note}")
        if geo:
            l, h, pas, oct_ = geo
            rgb = bytearray()
            for y in range(h):
                r = b2[y * pas * oct_:(y * pas + l) * oct_]
                rgb += bytes(v for v in r for _ in range(3)) if oct_ == 1 else bytes(v for i in range(0, len(r), 4) for v in r[i + 1:i + 4])
            nom = os.path.join(d, f"mem_{z.replace(':', '')}.png")
            framecmp.write_png(nom, l, h, bytes(rgb))
            print(f"image : {abrege(nom)}")
        else:
            print("\n".join(vide_mots(o & 0xFFFFFFFF, b2[:n])))
    return 0


def profil(c, args):
    """Temps processeur du jeu en marche : fils actifs (utilisateur, noyau), puis fonctions du plus chargé, avec leur appelant."""
    import profil as pr
    p = argparse.ArgumentParser(prog="xd jeu <jeu> profil", description=profil.__doc__)
    p.add_argument("--secs", type=float, default=3, help="durée du relevé (3)")
    p.add_argument("--fil", default="", help="numéro ou nom d'un autre fil que le plus chargé")
    p.add_argument("--pour", default="", metavar="RE", help="chemins d'appel des relevés qui passent par cette fonction (ou bibliothèque)")
    a = p.parse_args(args)
    st = cibles.lit_json(os.path.join(dossier_session(c), "radv-session.json"))
    if not st or not os.path.exists(f"/proc/{st['pids'][-1]}"):
        raise Refus(f"aucune partie en cours : xd jeu {c.tid} lance")
    return pr.profil(st["pids"][-1], a.secs, a.fil, a.pour)


def lignes(chemin):
    try:
        with open(chemin, encoding="utf-8", errors="replace") as f:
            yield from f
    except OSError:
        return


# -- une image entière ----------------------------------------------------------------------------------------------------------

FLOTTANTS = {10: 4, 26: 2, 43: 1}       # RenderFormat hôte -> demi-flottants par pixel : R16G16B16A16, R16G16, R16
NON_FINI = bytes(1 if (h >> 2) & 31 == 31 else 0 for h in range(256))      # octet fort d'un demi-flottant : exposant 31
NEGATIF = bytes(1 if h >= 0x81 and (h >> 2) & 31 != 31 else 0 for h in range(256))


def valeurs_douteuses(brut, largeur, canaux):
    """{« NaN/inf » | « négatif »: (nombre, x0, y0, x1, y1)} d'une cible en demi-flottants. Un seul pixel suffit : les flous l'étalent."""
    forts, out = brut[1::2], {}
    for nom, table in (("NaN/inf", NON_FINI), ("négatif", NEGATIF)):
        marques = forts.translate(table)
        n = marques.count(1)
        if not n:
            continue
        i, xs, ys = -1, [], []
        while (i := marques.find(1, i + 1)) >= 0 and len(xs) < 200000:
            xs.append(i // canaux % largeur)
            ys.append(i // canaux // largeur)
        out[nom] = (n, min(xs), min(ys), max(xs), max(ys))
    return out


def passes(journal, image):
    """Dessins d'une image vidée, réunis par état dans chaque passe (ordre de première apparition : nombre, sommets, premier et
    dernier numéro), entrecoupés de leurs résolutions."""
    out, vus = [], {}
    for l in lignes(journal):
        if m := re.search(r"\[resolvedump\] .*/(r\d+_\w+)\.ppm moyenne (\S+)", l):
            out.append(("resolution", m[1], m[2]))
            vus = {}
        elif m := re.search(r"\[drawtex f(\d+) (\d+)\] vs (\w+) ps (\w+) prim (\d+) count (\d+).*?surface (\w+) color_info (\w+) blend (\w+) mask (\w+) "
                            r"depth_info (\w+) depthctl (\w+)", l):
            if image and int(m[1]) != image:
                continue
            surf = int(m[7], 16)
            cle = (m[3][8:], m[4][8:], surf & 0x3FFF, 1 << ((surf >> 16) & 3), m[8], m[9], m[10][-4:], m[12])
            if cle not in vus:
                vus[cle] = [0, 0, int(m[2]), 0]
                out.append(("dessins", cle, vus[cle]))
            vus[cle][0] += 1
            vus[cle][1] += int(m[6])
            vus[cle][3] = int(m[2])
    return out


def resume_passes(texte, maxi=40):
    """Une ligne par résolution, avec les dessins qui la précèdent ; les lignes de dessins restent dans le fichier (plus de 100 par image)."""
    out, n, sommets = [], 0, 0
    for l in texte:
        if m := re.match(r"\s+(\d+) dessins +(\d+) sommets", l):
            n, sommets = n + int(m[1]), sommets + int(m[2])
        else:
            out.append(f"{l}  ← {n} dessins, {sommets} sommets")
            n = sommets = 0
    if n:
        out.append(f"après la dernière résolution : {n} dessins, {sommets} sommets")
    if len(out) > maxi:
        gardes = [i for i, l in enumerate(out) if "⚠" in l or i < maxi // 2 or i >= len(out) - maxi // 2]
        out = [out[i] for i in gardes] + [f"… {len(out) - len(gardes)} autres résolutions"]
    return out


def image(c, nom="image"):
    """Vide l'image suivante : planche de toutes les résolutions, passes dans l'ordre, NaN et négatifs, temps GPU des plus chers."""
    import framecmp
    d = dossier_session(c)
    vidage = os.path.join(d, "image")
    shutil.rmtree(vidage, ignore_errors=True)
    os.makedirs(vidage)
    journal = os.path.join(d, "out.log")
    if not os.path.isfile(journal):
        raise Refus(f"pas de session : xd jeu {c.tid} lance")
    depart = os.path.getsize(journal)
    open(os.path.join(d, "image.demande"), "w").close()
    fin, avant = time.time() + 30, -1
    while time.time() < fin:        # fini : la demande est consommée et plus rien ne s'écrit pendant 1 s
        time.sleep(1)
        n = sum(os.path.getsize(f) for f in glob.glob(os.path.join(vidage, "*")))
        if not os.path.exists(os.path.join(d, "image.demande")) and n == avant:
            break
        avant = n
    if os.path.exists(os.path.join(d, "image.demande")):
        raise Refus(f"aucune image rendue en 30 s (jeu arrêté ? xd log {abrege(d)}/dash.log)")
    extrait = os.path.join(vidage, "journal.txt")
    with open(journal, "rb") as f, open(extrait, "wb") as g:
        f.seek(depart)
        g.write(f.read())
    vues, texte = [], []
    for p in passes(extrait, 0):
        if p[0] == "dessins":
            vs, ps, pas, msaa, couleur, melange, masque, z = p[1]
            texte.append(f"  {p[2][0]:4} dessins {p[2][1]:7} sommets  vs {vs} ps {ps}  pas {pas} {msaa}x couleur {couleur} mélange {melange} masque {masque} Z {z}  n° {p[2][2]}" + (f"-{p[2][3]}" if p[2][0] > 1 else ""))
            continue
        brut = glob.glob(os.path.join(vidage, p[1] + ".ppm.raw.*"))
        alerte = ""
        if brut and (m := re.search(r"\.(\d+)x(\d+)x(\d+)f(\d+)$", brut[0])) and int(m[4]) in FLOTTANTS:
            with open(brut[0], "rb") as f:
                douteux = valeurs_douteuses(f.read(), int(m[1]), FLOTTANTS[int(m[4])])
            alerte = "".join(f"  {'⚠ ' if k == 'NaN/inf' else ''}{k} {n} en ({x0},{y0})-({x1},{y1})" for k, (n, x0, y0, x1, y1) in douteux.items())
        vues.append(os.path.join(vidage, p[1] + ".ppm"))
        texte.append(f"[{len(vues)}] {p[1]} moyenne {p[2]}{alerte}")
    with open(os.path.join(d, f"{nom}-passes.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(texte) + "\n")
    print("\n".join(resume_passes(texte)) + f"\n  détail des dessins : {abrege(d)}/{nom}-passes.txt")
    cadence = [l.rstrip() for l in lignes(journal) if l.startswith("[gpuprof]")]
    total = [i for i, l in enumerate(cadence) if "GPU total" in l]
    if total:
        print("\n".join(cadence[total[-1]:total[-1] + 7]))
    if vues:
        png = os.path.join(d, f"{nom}-passes.png")      # `shot:<nom>` écrit déjà <nom>.png
        framecmp.montage(vues, png, cols=min(6, len(vues)), case=(320, 180))
        print(f"planche {abrege(png)} : {len(vues)} résolutions, numéros de gauche à droite puis de haut en bas")
    return 0


def propre_au_shader(texte):
    """Ce qui distingue une traduction : constantes nommées (registre), entrées, littéraux et calculs. Sans l'en-tête commun, les
    déclarations de sortie, les mises à zéro et la table i0-i15, identiques d'un shader à l'autre."""
    noms = [f"{n}{t or ''}={r}" for n, t, r in re.findall(r"^\t(?:float4|uint|bool) (\w+)(\[\d+\])? : packoffset\((c\d+(?:\.[xyzw])?)\)", texte, re.M)
            if not re.search(r"Texture(3D|Cube)Descriptor|SamplerDescriptor|^xr_c\d+$", n)]
    corps = texte[max(0, texte.rfind("\nvoid main(") + 1):]
    bruit = re.compile(r"^\t(out float4 o\w+ : \w+,|in float4 i(TexCoord|Color)\d+ : \w+,|o\w+ = 0\.0;|(float4 )?r\d+ = 0\.0;|int4 i\d+ = int4\(vk::Raw.*"
                       r"|(int|bool|float|CubeMapData) (a0|aL|p0|ps|xeFetchIndex|texLod|cubeMapData) = .*)$|^#|^,$")
    return ("constantes : " + " ".join(noms) + "\n" if noms else "") + "\n".join(l for l in corps.splitlines() if l.strip() and not bruit.match(l))


def shader(c, cles):
    """Traduction HLSL des shaders désignés par leur clé (16 chiffres, ou les 8 derniers qu'affiche `image`). Première fois : balayage du jeu
    et traduction sans compilation, gardés dans le dossier de la session tant que le traducteur et les shaders manqués ne changent pas."""
    import recipe_build as rb
    base = os.path.join(dossier_session(c), "hlsl")
    manques = os.path.join(os.path.dirname(c.cache), "missing_shaders")
    marque = f"{c.cache} {rb.xenosrecomp_id()} {compte(os.path.join(manques, '*.bin'))}"
    fait = os.path.join(base, "fait")
    if not os.path.isfile(fait) or open(fait, encoding="utf-8").read() != marque:
        images = glob.glob(os.path.join(c.cache, "image", "*.bin"))
        if not images:
            raise Refus(f"image du jeu absente de {abrege(c.cache)} : xd jeu {c.tid} construit")
        shutil.rmtree(base, ignore_errors=True)
        os.makedirs(os.path.join(base, "conteneurs"))
        dossier_jeu = cibles.lit_json(os.path.join(c.cache, "build.ok")).get("game_dir") or cibles.lit_json(os.path.join(c.cache, "source.json")).get("game_dir") or "-"
        journal = os.path.join(base, "journal.log")
        recipe_util.run_logged([sys.executable, "-I", os.path.join(rb.GAMES, "_generic", "tools", "scan_shaders.py"), dossier_jeu, images[0],
                                os.path.join(base, "conteneurs"), manques, c.tid], journal)
        recipe_util.run_logged([rb.XENOSRECOMP, os.path.join(base, "conteneurs"), os.path.join(base, "vide.cpp"),
                                os.path.join(rb.XENOSRECOMP_DIR, "XenosRecomp", "shader_common.h")], journal,
                               env={**rb.xenosrecomp_env(rb.ngpu_shaders()), "XENOS_RECOMP_HLSL_DIR": base})
        with open(fait, "w", encoding="utf-8") as f:
            f.write(marque)
    if not cles:
        print(f"{compte(os.path.join(base, '*.hlsl'))} traductions : {abrege(base)}/<clé>_ps|vs.hlsl")
    for cle in cles:
        trouves = glob.glob(os.path.join(base, f"*{cle.upper()}_?s.hlsl"))
        if not trouves:
            raise Refus(f"{cle} absent des {compte(os.path.join(base, '*.hlsl'))} traductions de {abrege(base)}")
        for t in trouves:
            texte = open(t, encoding="utf-8", errors="replace").read()
            # l'en-tête commun (shader_common.h) est le même pour tous : seul le shader est montré
            print(f"== {abrege(t)}\n{propre_au_shader(texte)}")
    return 0


def commande(args, env=(), neuf=False, installe=False, options=()):
    if not args:
        return liste()
    nom, action, reste = args[0], args[1] if len(args) > 1 else "etat", args[2:]
    if action == "construit":
        return construit(nom, list(options) + reste)
    c = cibles.trouve(nom)
    if not c.cache:
        raise Refus(f"{c.nom} n'est pas un jeu ; `xd jeu` : liste")
    if action == "etat":
        return etat(c)
    if action == "lance":
        return lance(c, list(env), neuf, installe)
    if action == "joue":
        return joue(c, reste)
    if action == "image":
        return image(c, *(reste[:1] or ["image"]))
    if action == "shader":
        return shader(c, reste)
    if action == "trace":
        return trace(c, reste + list(options))
    if action == "memoire":
        return memoire(c, reste + list(options))
    if action == "profil":
        return profil(c, reste + list(options))
    if action == "fin":
        return sess("stop", os.path.basename(dossier_session(c))).returncode
    raise Refus(f"action « {action} » inconnue : etat construit lance joue image shader trace memoire profil fin")


if __name__ == "__main__" and sys.argv[1:2] == ["--garde"]:
    sys.exit(garde(sys.argv[2], int(sys.argv[3])))
if __name__ == "__main__" and sys.argv[1:2] == ["--joue"]:      # pendant une trace
    sys.exit(joue(cibles.trouve(sys.argv[2]), sys.argv[3:]))
