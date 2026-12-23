# SPDX-License-Identifier: GPL-3.0-or-later
"""Lecture ciblée des sources, docs et journaux (`tools/xd lis | cherche | log f RE | attend`) : rendre en un appel, sur
plusieurs cibles, le passage utile et lui seul, au lieu de plages de lignes devinées.

  lis f.cpp               plan : lignes et nom de chaque fonction, classe, section
  lis f.cpp:Nom g.h:120 h.py:40-80 d.md:titre   fonction, fonction contenant la ligne, plage, section
  cherche RE [chemins]    grep des fichiers suivis (hors tiers et généré), par fichier et par fonction, lignes coupées
"""
import ast
import bisect
import os
import re
import subprocess
import time

ACCOLADES = {"c", "cc", "cpp", "h", "hpp", "inc", "hlsl", "java"}
JETONS = re.compile(r'//[^\n]*|/\*.*?\*/|\bR"(?P<d>[^()\\\s]*)\(.*?\)(?P=d)"|"(?:\\.|[^"\\\n])*"|\'(?:\\[^\n\']{1,5}|\\\'|[^\'\\\n])\''
                    r'|^[ \t]*#[^\n]*(?:\\\n[^\n]*)*|[{};]', re.S | re.M)
CONTROLE = re.compile(r"^(if|else|for|while|do|switch|try|catch|return|case|default)\b")
EXCLUS = [":!*third_party/*", ":!*thirdparty/*", ":!*/generated/*", ":!tools/d3d_signatures/*.json", ":!docs/historique/*", ":!LICENSE*"]
GENERES = ("generated", "thirdparty", "third_party", ".git", "__pycache__")


def coupe(l, n):
    return l if len(l) <= n else f"{l[:n]}…(+{len(l) - n})"


def autour(l, rx, n):
    """La ligne, réduite à n caractères autour du premier motif."""
    l = l.strip()
    if len(l) <= n:
        return l
    m = rx.search(l) if rx else None
    d = max(0, min((m.start() if m else 0) - n // 3, len(l) - n))
    return ("…" if d else "") + l[d:d + n] + ("…" if d + n < len(l) else "")


# --------------------------------------------------------------------------- plan d'un fichier : [(début, fin, nom, niveau)]
def nom_c(tete):
    """(nom, transparent) du bloc ouvert après `tete` ; nom None : bloc sans intérêt (initialiseur, contrôle)."""
    t = " ".join(tete.split())
    t = re.sub(r"^((public|private|protected|signals|slots)\s*:\s*)+", "", t)
    if not t or CONTROLE.match(t):
        return None, False
    if re.match(r'(inline )?namespace\b|extern "C(\+\+)?"$|extern$', t):
        return None, True
    s = re.sub(r"^template\s*<.*?>\s*(?=(class|struct|union|enum|[\w:]))", "", t)
    m = re.match(r"(?:(?:typedef|static|const|public|private|protected|final|abstract|export)\s+)*(class|struct|union|enum(?: class| struct)?|interface|cbuffer)\b\s*(?:\w+\([^)]*\)\s*|alignas\([^)]*\)\s*)*([\w:]*)", s)
    if m and not re.search(r"\)\s*(const|noexcept|override|final)*\s*$", s):
        return f"{m.group(1)} {m.group(2)}".strip(), not m.group(1).startswith("enum")
    p = s.find("(")
    if p > 0:
        avant = s[:p].rstrip()
        if re.search(r"(^|[^=!<>])=($|[^=])", avant) and "operator" not in avant:
            m = re.search(r"([\w:]+)\s*=", avant)       # lambda nommée au niveau du fichier
            return (m.group(1), False) if m and "[" in s else (None, False)
        m = re.search(r"(operator\s*[^\s\w]+|operator\s+\w+|[\w:~]+(?:<[^()]*>)?)$", avant)
        if m:
            n = m.group(1)
            if re.fullmatch(r"[A-Z][A-Z0-9_]+", n):     # macro : `EXPORT(Nom, ...) {`
                a = re.match(r"\s*([\w:\"]+)", s[p + 1:])
                n += f"({a.group(1)})" if a else ""
            return n, False
    m = re.search(r"([\w:]+)(\s*\[[^\]]*\])*\s*=?$", s)     # table initialisée
    return (m.group(1), False) if m and s.endswith(("=", "]")) else (None, False)


def plan_c(src):
    sortie, pile, conditions = [], [], []
    debuts = [m.start() for m in re.finditer("\n", src)]
    ligne = lambda p: bisect.bisect_left(debuts, p) + 1
    dernier, opaque = 0, 0        # fin de l'instruction précédente ; profondeur dans un bloc opaque
    morceaux = []                 # texte utile (sans commentaires ni directives) depuis `dernier`
    membre = 0                    # profondeur dans un membre initialisé : `Classe::Classe() : a{1}, b(2) {`
    for m in JETONS.finditer(src):
        j = m.group()
        if membre:
            membre += {"{": 1, "}": -1}.get(j, 0)
            dernier = m.end()
            continue
        if j in "{};":
            morceaux.append((dernier, src[dernier:m.start()]))
            if j == "{" and not opaque and re.search(r"\)\s*(noexcept\s*)?:[^:].*[\w>]\s*$", "".join(x for _, x in morceaux), re.S):
                membre, dernier = 1, m.end()
                continue
            if j == "{":
                if opaque:
                    opaque += 1
                else:
                    # macros sans « ; » seules sur leur ligne avant la définition : elles n'en font pas partie
                    brut = "".join(x for _, x in morceaux)
                    tete = re.sub(r"\A(\s*[A-Z][A-Z0-9_]+\([^()\n]*\)[ \t]*\n)+(?=\s*\S)", "", brut)
                    saute, debut = len(brut) - len(tete), m.start()
                    for p, x in morceaux:
                        utile = len(x) - len(x[saute:].lstrip()) if saute < len(x) else len(x)
                        if utile < len(x):
                            debut = p + utile
                            break
                        saute = max(0, saute - len(x))
                    nom, transparent = nom_c(tete)
                    pile.append((nom, ligne(debut), len([1 for x in pile if x[0]]), transparent))
                    if not transparent:
                        opaque = 1
            elif j == "}":
                if opaque > 1:
                    opaque -= 1
                elif pile:
                    opaque = 0
                    nom, debut, niveau, _ = pile.pop()
                    if nom:
                        sortie.append((debut, ligne(m.start()), nom, niveau))
            morceaux, dernier = [], m.end()
        elif j.lstrip().startswith("#"):
            morceaux.append((dernier, src[dernier:m.start()]))
            dernier = m.end()
            d = re.match(r"\s*#\s*(\w+)", j)
            d = d.group(1) if d else ""
            # branches exclusives : chacune repart de la profondeur du #if (accolades ouvertes deux fois)
            if d in ("if", "ifdef", "ifndef"):
                conditions.append((list(pile), opaque))
            elif d in ("else", "elif") and conditions:
                pile, opaque = list(conditions[-1][0]), conditions[-1][1]
            elif d == "endif" and conditions:
                conditions.pop()
        elif j.startswith(("//", "/*")):
            morceaux.append((dernier, src[dernier:m.start()] + " "))
            dernier = m.end()
    return sorted(set(sortie))


def plan_py(src):
    sortie = []

    def visite(noeuds, prefixe, niveau):
        for n in noeuds:
            if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                debut = min([n.lineno] + [d.lineno for d in n.decorator_list])
                sortie.append((debut, n.end_lineno, prefixe + n.name, niveau))
                if isinstance(n, ast.ClassDef):
                    visite(n.body, prefixe + n.name + ".", niveau + 1)
            elif isinstance(n, ast.Assign) and not niveau and n.end_lineno - n.lineno > 3 and isinstance(n.targets[0], ast.Name):
                sortie.append((n.lineno, n.end_lineno, n.targets[0].id, 0))
            elif isinstance(n, (ast.If, ast.Try)) and not niveau:
                visite(n.body, prefixe, niveau)
    try:
        visite(ast.parse(src).body, "", 0)
    except (SyntaxError, ValueError):
        return []
    return sorted(sortie)


def plan_titres(src, rx):
    """Sections (md, toml, cmake) : du titre à celui de même niveau ou supérieur."""
    lignes, t, bloc = src.split("\n"), [], False
    for i, l in enumerate(lignes, 1):
        if l.startswith("```"):
            bloc = not bloc
        m = None if bloc else rx.match(l)
        if m:
            t.append((i, len(m.group(1)), m.group(2).strip()))
    fin = len(lignes)
    return [(i, next((j - 1 for j, n2, _ in t[k + 1:] if n2 <= n), fin), nom, n - 1) for k, (i, n, nom) in enumerate(t)]


def plan_sh(src):
    sortie, ouvert = [], None
    for i, l in enumerate(src.split("\n"), 1):
        m = re.match(r"(?:function\s+)?([\w-]+)\s*\(\)\s*\{(.*)", l)
        if m and ouvert is None:
            if m.group(2).rstrip().endswith("}"):
                sortie.append((i, i, m.group(1), 0))
            else:
                ouvert = (i, m.group(1))
        elif ouvert and l.startswith("}"):
            sortie.append((ouvert[0], i, ouvert[1], 0))
            ouvert = None
    return sortie


def plan(chemin, src):
    ext = chemin.rsplit(".", 1)[-1].lower() if "." in os.path.basename(chemin) else ""
    if ext in ACCOLADES:
        return plan_c(src)
    if ext == "py" or re.match(r"#!.*python", src):
        return plan_py(src)
    if ext == "md":
        return plan_titres(src, re.compile(r"(#+)\s+(.*)"))
    if ext == "toml":
        return plan_titres(src, re.compile(r"(\[)\[?([^\]]+)\]"))
    if ext == "sh" or re.match(r"#!.*sh\b", src):
        return plan_sh(src)
    return []


def contenant(p, n):
    """Élément le plus étroit du plan qui contient la ligne n (None : aucun)."""
    return min((e for e in p if e[0] <= n <= e[1]), key=lambda e: e[1] - e[0], default=None)


def lit(chemin):
    with open(chemin, encoding="utf-8", errors="replace") as f:
        return f.read()


# --------------------------------------------------------------------------- lis
def affiche_plan(chemin, src, p, maxi, filtre=None):
    p = [e for e in p if not filtre or re.search(filtre, e[2], re.I)]
    print(f"== {chemin} ({src.count(chr(10))} lignes, {len(src) / 1000:.0f} Ko, {len(p)} éléments)")
    vus = p
    if len(p) > maxi:           # trop long : les plus gros, dans l'ordre du fichier
        seuil = sorted((e[1] - e[0] for e in p), reverse=True)[maxi - 1]
        vus = [e for e in p if e[1] - e[0] >= seuil][:maxi]
    for d, f, nom, niveau in vus:
        print(f"{'  ' * niveau}{d}-{f} {coupe(nom, 90)}")
    if len(vus) < len(p):
        print(f"… {len(p) - len(vus)} petits éléments masqués (--filtre RE, --max N)")


def affiche_plage(chemin, lignes, d, f, nom, maxi):
    d, f = max(1, d), min(f, len(lignes))
    print(f"== {chemin}:{d}-{f} {nom}".rstrip())
    fin = min(f, d + maxi - 1)
    print("\n".join(coupe(l.rstrip(), 1500) for l in lignes[d - 1:fin]))
    if fin < f:
        print(f"… {f - fin} lignes de plus : {chemin}:{fin + 1}-{f}")


def choisit(p, cible):
    """Éléments désignés : nom exact, sinon dernier composant, sinon mot du nom, sinon sous-chaîne (sans casse)."""
    c = cible.lower()
    for test in (lambda n: n == cible, lambda n: re.split(r"::|\.|\s", n)[-1] == cible,
                 lambda n: re.search(rf"(?<!\w){re.escape(c)}(?!\w)", n.lower()), lambda n: c in n.lower()):
        r = [e for e in p if test(e[2])]
        if r:
            return [e for e in r if not any(x is not e and x[0] <= e[0] and e[1] <= x[1] for x in r)]   # sans les emboîtés
    return []


def lis(cibles, racine, maxi=300, filtre=None):
    """Rend 0, ou 1 si une cible est introuvable."""
    rc = 0
    fichier = ""
    for c in cibles:
        chemin, _, quoi = c.partition(":")
        chemin = chemin or fichier          # « :Autre » : même fichier que la cible précédente
        if not os.path.isfile(chemin):
            r = subprocess.run(["git", "-C", racine, "ls-files", "--", f"*{os.path.basename(chemin) or '?'}"], capture_output=True, text=True).stdout.split()
            r = [x for x in r if f"/{x}".endswith(f"/{chemin}")] or r
            r = [x for x in r if not any(f"/{t}/" in f"/{x}" for t in GENERES)] or r
            if len(r) != 1:
                print(f"== {chemin} : introuvable" + (f", candidats : {' '.join(r[:8])}" if r else ""))
                rc = 1
                continue
            chemin = os.path.relpath(os.path.join(racine, r[0]))
        fichier = chemin
        src = lit(chemin)
        lignes = src.split("\n")
        p = plan(chemin, src)
        m = re.fullmatch(r"(\d+)(?:-(\d+))?:?.*", quoi)     # « f:120: texte » collé depuis un grep ou le compilateur
        if not quoi:
            if p:
                affiche_plan(chemin, src, p, maxi if maxi != 300 else 150, filtre)
            else:
                affiche_plage(chemin, lignes, 1, len(lignes), "", maxi)
        elif m and m.group(2):
            affiche_plage(chemin, lignes, int(m.group(1)), int(m.group(2)), "", max(maxi, 600))
        elif m:
            n = int(m.group(1))
            e = contenant(p, n)
            if e and e[1] - e[0] < 120:
                affiche_plage(chemin, lignes, e[0], e[1], e[2], maxi)
            else:       # fonction longue : fenêtre autour de la ligne, bornée à la fonction
                d, f = (max(e[0], n - 30), min(e[1], n + 50)) if e else (n - 30, n + 50)
                affiche_plage(chemin, lignes, d, f, f"dans {e[2]} {e[0]}-{e[1]}" if e else "", maxi)
        else:
            r = choisit(p, quoi)
            if not r:
                print(f"== {chemin} : « {quoi} » introuvable dans le plan ; `cherche` pour le texte")
                rc = 1
            elif len(r) > 4:
                affiche_plan(chemin, src, r, maxi)
            for e in r if len(r) <= 4 else []:
                affiche_plage(chemin, lignes, e[0], e[1], e[2], maxi)
    return rc


# --------------------------------------------------------------------------- cherche
def lance_grep(motif, chemins, racine, casse):
    opts = ["-nIP"] + ([] if casse else ["-i"])
    # fichiers suivis ou nouveaux ; un chemin hors de git (journaux, out/, generated/) passe par grep
    suivis = all(subprocess.run(["git", "ls-files", "--error-unmatch", "--", c], capture_output=True).returncode == 0 for c in chemins)
    if not chemins or suivis:
        r = subprocess.run(["git", "grep", "--untracked", "--no-color", "--full-name", "-z"] + opts + ["-e", motif, "--"]
                           + (chemins or [racine]) + [x for x in EXCLUS if not any(x.strip(":!*/").split("*")[0].strip("/") in c for c in chemins)],
                           capture_output=True, cwd=None if chemins else racine)
        base = racine
    else:
        r = subprocess.run(["grep", "-r", "-H", "-Z", "-a"] + opts + [f"--exclude-dir={x}" for x in GENERES if not any(x in c for c in chemins)]
                           + ["-e", motif, "--"] + chemins, capture_output=True)
        base = ""
    if r.returncode > 1:
        raise ValueError(r.stderr.decode("utf-8", "replace").strip()[:300])
    trouve = {}
    for l in r.stdout.decode("utf-8", "replace").split("\n"):
        m = re.match(r"([^\0]+)\0(\d+)[\0:](.*)", l, re.S)
        if m:
            f = os.path.relpath(os.path.join(base, m.group(1))) if base else m.group(1)
            trouve.setdefault(f, []).append((int(m.group(2)), m.group(3)))
    return trouve


def cherche(motif, chemins, racine, maxi=40, casse=True, liste=False):
    motif = motif.replace(r"\|", "|")       # habitude de grep sans -E
    try:
        trouve = lance_grep(motif, chemins, racine, casse)
    except ValueError as e:
        print(e)
        return 2
    total = sum(map(len, trouve.values()))
    if not total:
        print("aucun résultat")
        return 1
    try:
        rx = re.compile(motif, 0 if casse else re.I)
    except re.error:
        rx = None
    if liste:
        print("\n".join(f"{len(v):5d} {f}" for f, v in sorted(trouve.items(), key=lambda x: -len(x[1]))))
        return 0
    par_fichier = total if total <= maxi else max(2, maxi // len(trouve))
    reste, tus = maxi, []
    for f, v in sorted(trouve.items(), key=lambda x: -len(x[1])):
        if reste <= 0:
            tus.append(f"{f} ({len(v)})")
            continue
        try:
            p = plan(f, lit(f)) if os.path.getsize(f) < 2_000_000 else []
        except OSError:
            p = []
        montre = v[:min(par_fichier, reste)]
        reste -= len(montre)
        print(f"{f}" + (f" ({len(montre)} sur {len(v)})" if len(montre) < len(v) else ""))
        avant = None
        for n, l in montre:
            e = contenant(p, n)
            print(f" {n}" + (f" [{coupe(e[2], 60)}]" if e and e is not avant and n != e[0] else "") + f" {autour(l, rx, 300 if f.endswith('.md') else 160)}")
            avant = e
    if tus:
        print(f"… {len(tus)} fichiers de plus : {', '.join(tus[:15])}{' …' if len(tus) > 15 else ''}")
    if total > maxi:
        print(f"{total} résultats dans {len(trouve)} fichiers (-n N pour plus, -l pour les comptes)")
    return 0


# --------------------------------------------------------------------------- journaux et attentes
ENTETE = re.compile(r"\s*\[?(?:\d{4}-\d\d-\d\d[ T])?(\d\d:\d\d:\d\d)[.,\d]*\]?\s*(?:\[(\w+)\] \[\w+\] )?(?:\[t\d+\] )?")


def journal(chemin, motif, maxi=40, casse=False):
    """Lignes du journal qui répondent au motif, les répétitions (aux nombres près) réunies : heure, nombre, première, dernière."""
    rx = re.compile(motif.replace(r"\|", "|"), 0 if casse else re.I)
    groupes, total = {}, 0
    with open(chemin, encoding="utf-8", errors="replace") as f:
        for n, l in enumerate(f, 1):
            if not rx.search(l):
                continue
            total += 1
            # [date heure] [niveau] [catégorie] [tN] texte : l'heure est gardée, le niveau seulement s'il alerte
            m = ENTETE.match(l)
            corps = (f"[{m.group(2)}] " if m and m.group(2) in ("error", "critical", "warning") else "") + l[m.end() if m else 0:].strip()
            cle = re.sub(r"0x[0-9A-Fa-f]+|\b[0-9A-F]{8}\b|\d+", "#", corps)[:120]
            g = groupes.setdefault(cle, [0, n, m.group(1) if m else "", corps, "", ""])
            g[0] += 1
            if g[0] > 1:
                g[4], g[5] = (m.group(1) if m else ""), corps
    for nb, n, h, corps, h2, dernier in list(groupes.values())[:maxi]:
        print(f"{n} {h} {autour(corps, rx, 200)}".replace("  ", " ") + (f"  (x{nb}, dernier {h2}" + (f" : {autour(dernier, rx, 120)}" if dernier != corps else "") + ")" if nb > 1 else ""))
    print(f"{total} lignes, {len(groupes)} distinctes" + (f", {maxi} montrées" if len(groupes) > maxi else ""))
    return 0 if total else 1


def vivant(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return False


def attend(fichier=None, motif=None, pid=None, maxi=540, fin=5, pas=0.5):
    """Attente bornée en un appel. 0 : motif vu (ou processus fini, sans motif) ; 1 : délai ; 3 : processus mort sans le motif."""
    rx = re.compile(motif.replace(r"\|", "|")) if motif else None
    debut, position, vu, etat = time.time(), 0, None, 1
    reste = ""
    while True:
        mort = pid is not None and not vivant(pid)      # lu avant le journal : ses dernières lignes comptent
        if fichier and rx and os.path.exists(fichier):
            if os.path.getsize(fichier) < position:     # journal recommencé
                position, reste = 0, ""
            with open(fichier, "rb") as f:
                f.seek(position)
                bloc = f.read()
                position += len(bloc)
            *lignes, reste = (reste + bloc.decode("utf-8", "replace")).split("\n")
            vu = next((l for l in lignes + [reste] if rx.search(l)), None)
        if vu is not None or (mort and not rx):
            etat = 0
            break
        if mort:
            etat = 3
            break
        if time.time() - debut >= maxi:
            break
        time.sleep(pas)
    print({0: "vu" if rx else "processus fini", 1: "délai dépassé", 3: "processus mort sans le motif"}[etat] + f" en {time.time() - debut:.0f} s"
          + (f" : {autour(vu, rx, 200)}" if vu else ""))
    if fichier and os.path.exists(fichier) and (etat or not rx) and fin:
        with open(fichier, "rb") as f:
            f.seek(max(0, os.path.getsize(fichier) - 20000))
            print("\n".join(coupe(l, 240) for l in f.read().decode("utf-8", "replace").splitlines()[-fin:]))
    return etat
