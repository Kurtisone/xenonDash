# SPDX-License-Identifier: GPL-3.0-or-later
"""Cohérence docs <-> code : fichiers et variables cités par les docs actives, renvois du code vers les docs.

runtime/ n'est pas contrôlé côté renvois (le modifier reconstruit le runtime).
"""
import functools
import os
import re
import subprocess
import unittest

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SUIVIS = subprocess.run(["git", "-C", RACINE, "ls-files", "--cached", "--others", "--exclude-standard"],
                        capture_output=True, text=True, check=True).stdout.splitlines()
PRESENTS = [f for f in SUIVIS if os.path.isfile(os.path.join(RACINE, f))]
DOCS = [f for f in PRESENTS if f in ("CLAUDE.md", "PLAN.md", "README.md") or re.fullmatch(r"(docs|\.claude/agents)/[^/]+\.md", f)]
CODE = [f for f in PRESENTS if not f.startswith("docs/") and not f.endswith(".md") and "/generated/" not in f]
# Variables citées comme supprimées
SUPPRIMEES = {"XD_SDK"}
# Dossiers de tête dont un chemin cité doit exister dans le dépôt
TETES = ("tools/", "docs/", "common/", "runtime/", "native_gpu/", "ngpu_core/", "dashboards/", "games/", "cmake/", "patches/", "symbols/")
# Produits locaux (non versionnés) que les docs peuvent citer
LOCAUX = re.compile(r"(^|/)(out|assets|generated|build|runs|work)(/|$)")


@functools.cache
def lire(f):
    with open(os.path.join(RACINE, f), encoding="utf-8", errors="replace") as h:
        return h.read()


def developpe(mot):
    """`a{b,c}d` -> abd, acd (récursif) ; `x.{h,cpp}` compris."""
    m = re.search(r"\{([^{}]*,[^{}]*)\}", mot)
    if not m:
        return [mot]
    return [r for c in m.group(1).split(",") for r in developpe(mot[:m.start()] + c + mot[m.end():])]


def extraits(texte):
    """Mots des passages `code` d'une doc."""
    for bloc in re.findall(r"`([^`\n]+)`", texte):
        yield from bloc.split()


class Docs(unittest.TestCase):
    def test_chemins_cites(self):
        dossiers = {os.path.dirname(f) for f in PRESENTS}
        dossiers |= {"/".join(d.split("/")[:i]) for d in dossiers for i in range(1, d.count("/") + 1)}
        sous_modules = {f for f in SUIVIS if os.path.isdir(os.path.join(RACINE, f))}
        connus = set(PRESENTS) | dossiers | sous_modules
        absents = []
        for doc in DOCS:
            for mot in extraits(lire(doc)):
                for p in developpe(mot):
                    p = re.sub(r"(:\w+)?[.,;:)]*$", "", p).rstrip("/")
                    if not p.startswith(TETES) or re.search(r"[<>*…$|=\[{}]", p) or LOCAUX.search(p):
                        continue
                    if p not in connus:
                        absents.append(f"{doc} : {p}")
        self.assertEqual(sorted(set(absents)), [])

    def test_variables_citees(self):
        code = "\n".join(lire(f) for f in CODE)
        connues = set(re.findall(r"(?:DASH|XD|XENONDASH)_[A-Z0-9_]*[A-Z0-9]", code)) - SUPPRIMEES
        absentes = []
        for doc in DOCS:
            texte = lire(doc)
            for mot in re.findall(r"(?:DASH|XD|XENONDASH)_(?:[A-Z0-9_]|\{[^{}`\n]*\})+", texte):
                for v in developpe(mot):
                    v = re.split(r"[={ ]", v)[0]
                    if v.endswith(("_", "…")) or "}" in v:      # préfixe seul (DASH_HUD_*), « etc. » ou accolades sans liste
                        continue
                    if v not in connues and v not in SUPPRIMEES:
                        absentes.append(f"{doc} : {v}")
        self.assertEqual(sorted(set(absentes)), [])

    def test_touches_annoncees(self):
        """Une touche F1-F12 promise à l'utilisateur est liée quelque part (F6 était restée annoncée un mois après sa suppression)."""
        liees = set(re.findall(r'RegisterBind\(\s*"\w+",\s*"(F\d+)"', "\n".join(lire(f) for f in CODE if f.endswith(".cpp"))))
        absentes = {f"{f} : {t}" for f in ("README.md", "tools/appimage/AppRun", "games.example.toml")
                    for t in re.findall(r"\bF(?:[1-9]|1[0-2])\b", lire(f)) if t not in liees}
        self.assertEqual(sorted(absentes), [])

    def test_renvois_du_code(self):
        """« docs/x.md », « docs/x.md, palier N » et « docs/x.md, « Section » » du code doivent mener quelque part."""
        casses = []
        for f in CODE:
            if f.startswith(("runtime/", "tools/tests/")):
                continue
            texte = re.sub(r"\n\s*(//|#)\s*", " ", lire(f))     # renvois coupés sur deux lignes de commentaire
            for m in re.finditer(r"docs/([a-z0-9_]+)\.md", texte):
                doc = f"docs/{m.group(1)}.md"
                if doc not in DOCS:
                    casses.append(f"{f} : {doc} absent")
                    continue
                suite, cible = texte[m.end():m.end() + 80], lire(doc)
                palier = re.match(r",? palier ([A-Z]\d?)\b", suite)
                if palier and not re.search(rf"[Pp]alier {palier.group(1)}\b", cible):
                    casses.append(f"{f} : {doc} sans palier {palier.group(1)}")
                section = re.match(r",? « ([^»]+) »", suite)
                if section and section.group(1) not in cible:
                    casses.append(f"{f} : {doc} sans « {section.group(1)} »")
        self.assertEqual(sorted(set(casses)), [])

    def test_ancien_nom_du_runtime(self):
        """Le runtime s'appelle `runtime` (fork indépendant) : ni `rexglue`, ni `rex::`, ni macros `REX*` hors NOTICE, mention d'origine (CLAUDE.md, PLAN.md, technique.md, crédits des README)."""
        motif = re.compile(r"\brex::|\bREX(CVAR|LOG)|\bREX_[A-Z]")
        trouves = []
        for f in PRESENTS:
            if f in ("NOTICE", "CLAUDE.md", "PLAN.md", "README.md", "docs/technique.md") or f.startswith(("runtime/thirdparty/", "ngpu_core/translator/thirdparty/", "tools/tests/test_docs.py")):
                continue
            t = lire(f)
            if "rexglue" in t.lower() or (("rex::" in t or "REX" in t) and motif.search(t)):    # 28 Mo de texte : littéraux d'abord
                trouves.append(f)
        self.assertEqual(trouves, [])


if __name__ == "__main__":
    unittest.main()
