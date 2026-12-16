# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/deck_checklist.py : détection depuis un journal, rapport, mise à jour du tableau de REPRISE.md."""
import datetime
import json
import os
import re
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
import deck_checklist as dc  # noqa: E402

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
JOURNAL = """dash starting
[kinect] micro : trames remises à XAM 31.2/s (total 10, perdues 0, requêtes en attente 1) ; crêtes : traité 5/32767, micros 7/2^31
[nui] cadence des squelettes vus par dash : 30.0 appels/s, 27.5 trames nouvelles/s, joueur suivi 88 %
[avatar] XamLaunchAvatarEditor(utilisateur 0) : lancement
"""


class Checklist(unittest.TestCase):
    def ecrit(self, d, nom, texte):
        p = os.path.join(d, nom)
        with open(p, "w", encoding="utf-8") as f:
            f.write(texte)
        return p

    def test_detection(self):
        with tempfile.TemporaryDirectory() as d:
            r = dc.detecte(self.ecrit(d, "j.log", JOURNAL))
        self.assertEqual(r["audio_micros"][0], "ok")
        self.assertEqual(r["cadence"][0], "ok")
        self.assertEqual(r["avatar"][0], "ok")
        self.assertEqual(r["sans_gel"][0], "ok")

    def test_cadence_avec_presentations(self):
        with tempfile.TemporaryDirectory() as d:
            r = dc.detecte(self.ecrit(d, "j.log", "[nui] cadence des squelettes vus par dash : 30.0 appels/s, 14.3 trames nouvelles/s, joueur suivi 100 %, 28.6 presentations/s\n"))
        self.assertIn("pour 28.6 présentations/s", r["cadence"][1])

    def test_cadence_faible_et_gel(self):
        with tempfile.TemporaryDirectory() as d:
            r = dc.detecte(self.ecrit(d, "j.log", "[nui] cadence des squelettes : 9.0 appels/s, 9.0 trames nouvelles/s, joueur suivi 100 %\n"
                                      "[gel] dash.xex n'appelle plus XamIsUIActive\n"))
        self.assertEqual(r["cadence"][0], "ko")
        self.assertEqual(r["sans_gel"][0], "ko")

    def test_lignes_du_tableau_sans_reponse_inchangees(self):
        rapport = {"date": "2026-12-15", "journal": "j.log", "items": {
            "a": {"libelle": "A", "ligne": "Skeleton cadence", "etat": "ok", "preuve": ""},
            "b": {"libelle": "B", "ligne": "Tuner / Sign in / OOBE wave", "etat": "ok", "preuve": ""},
            "c": {"libelle": "C", "ligne": "Tuner / Sign in / OOBE wave", "etat": "inconnu", "preuve": ""}}}
        self.assertEqual(list(dc.lignes_tableau(rapport)), ["Skeleton cadence"])
        rapport["items"]["c"]["etat"] = "ko"
        self.assertIn("✗", dc.lignes_tableau(rapport)["Tuner / Sign in / OOBE wave"])

    def test_chaque_ligne_cible_existe_dans_reprise(self):
        with open(os.path.join(RACINE, "docs", "REPRISE.md"), encoding="utf-8") as f:
            texte = f.read()
        tableau = texte.split("## Deck validation checklist")[1]
        lignes = [m.group(1) for m in re.finditer(r"^\| (.+?) \|", tableau, re.M)]
        for _, _, ligne, _, _ in dc.ITEMS:
            if ligne:
                self.assertTrue(any(l.startswith(ligne) for l in lignes), ligne)

    def test_doc_apply(self):
        with tempfile.TemporaryDirectory() as d:
            j = self.ecrit(d, "j.log", JOURNAL)
            rp = os.path.join(d, "r.json")
            sys.argv = ["x", "analyse", j, "--out", rp]
            dc.main()
            reprise = self.ecrit(d, "REPRISE.md", "## Deck validation checklist\n\n| item | state |\n|---|---|\n"
                                 "| Skeleton cadence | ✓ 10/12 9 fps |\n| Avatar editor | ✗ |\n\n## Autre\n| Audio: mics | x |\n")
            sys.argv = ["x", "doc", rp, "--apply", "--reprise", reprise]
            dc.main()
            with open(reprise, encoding="utf-8") as f:
                t = f.read()
        jour = datetime.date.today().strftime("%d/%m")  # la date écrite est celle du jour
        self.assertIn(f"| Skeleton cadence | ✓ {jour}", t)
        self.assertIn(f"| Avatar editor | ✓ {jour}", t)
        self.assertIn("| Audio: mics | x |", t)  # hors section : intact
        self.assertEqual(json.loads(json.dumps({"ok": 1}))["ok"], 1)


if __name__ == "__main__":
    unittest.main()
