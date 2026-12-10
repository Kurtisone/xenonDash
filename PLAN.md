# Plan

But : 1 version/interface (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zéro variante, natif (D3D + XAM recompilés), AppImage, lance des jeux recompilés. Front : Kinect ; Blades/Metro reportés (demande utilisateur). Récit : `docs/historique/plan-2026-12.md`.

## Décisions

- Runtime ReXGlue dérivé `runtime/` ; XAM recompilé si `xam.xex` complet, sinon HLE (6770).
- GPU natif (`ngpu_core`) ; jeu sans rendu natif = refusé ; Xenia/`xenos` = oracle.
- Lecteur optique vide et muet (simulation supprimée) ; jeux via `~/XenonDash/Games`.
- GPL-3.0 ; binaires recompilés = usage perso, jamais publiés.

## Phases

✓ P0 multi-versions, P1 STFS, P2 chaîne de portage, P5 lancement jeux, P6 AppImage, P7 natif Kinect. ~✓ P4 XAM recompilé, P8 recompilation à la demande. P3 Blades : partiel, reporté. ✗ 6770 en XAM recompilé (XAM = base 1888 chiffrée + delta : `xam.xex` complet à trouver) ; ✗ 17559 démarré par défaut sur XAM recompilé (`DASH_XAM_MODULE` dans `main.cpp`, mesurer) ; ✗ portage 9199 NXE.

## To-Do Kinect 13604 (priorité ; ~ = en cours/à vérifier Deck)

- ~ **Squelette** : « 0 suivi(s) », vue noire, Hand Tracking → `REPRISE.md`.
- ✓ **SIGSEGV `DASH_KINECT_FIRSTUSE=1`** : plus reproduit (3/3, 3/12) ; capture OOBE noire sous lavapipe à vérifier.
- ~ **Calibration complète** (code 14, registration op 16) : à vérifier capteur (`REPRISE.md`).
- ~ **Deck, AppImage 1/12** : gel post-connexion, Kinect Tuner réglages, accès USB ACL → valider Mode Bureau + Mode Jeu.
- ~ **Avatar** : `AvatarEditor.xex` recompilé, ✓ banc, à vérifier Deck. Reste : Marketplace, branches `0x920E7EC0`/`0x92231D1C`, Family Settings, profil de la seule manette 2, icônes de grilles (`xam_recompile.md`).
- ✗ **Toast « signed out »** : déconnexion hors de l'étape XAM qui met le toast en file ; chercher autre chemin (pas dans `XN_`).
- ✗ **UI Xbox** : bouton Achievements du hub ; texte de boîte figé (`XuiTextElementSetText`) ; `XamIsUIActive` encore HLE pour relances de la boîte résolution.
- ✗ **Profil** : `XamUserReadProfileSettings(Ex)`/`Write` → XAM (image joueur disparaît).
- ✗ **Succès** débloqués par un titre, notifications `XN_`.
- ✗ **Résolutions** : mode annoncé, rendu reste 1280x720 (32:9 reporté).
- ✗ **Médias** : lecture ; sources Computer/Portable Device/Current Disc ; lecteur réel `\Device\CdRom0`.
- ~ **Jeux** : Kinect Adventures! intro+copyright (menu attend joueur suivi) ; Deck 6/12 : recompilation relancée à chaque lancement (raison journalisée « reconstruction : … » par `Build.ok()`, ? shaders manqués) ; générique à améliorer : notifications, rendu final ; Trials Fusion image noire ; Crackdown (recette dédiée) ; ISO/GOD réels.
- ~ **Audio Kinect** : micros + voix « Xbox » ✓ Deck ; calibration audio ✓ banc (étape 1), Deck 6/12 : retour au menu (journal attendu).
- ✗ **Kinect Hub, profil connecté** (Deck 6/12) : tuiles Avatar Editor et Achievements sans effet, « Sign In » toujours affiché.

## Entretien

- ✗ **Décision utilisateur** : `dashboards/2.0.13604.0/avatar/generated/` (95 fichiers MS traduits versionnés) ; purge d'historique = force-push.
- ✓ Amont ReXGlue v0.12 (`880528c8`) : reprise ciblée faite 3/12 (lots 1-3 ; écartés : modèle objets/fils v0.12, `b5c771f9` certificat fabriqué, signature déjà servie par `kernel_localkey.cpp`) ; tests runtime 1707/1707 ; détail → `historique/plan-2026-12.md` « Entretien ». Suivre : `git fetch https://github.com/rexglue/rexglue-sdk main:refs/amont/main`.
- ✗ `work/notes/` (hors dépôt, cité par `kinect.md`) : exemplaire unique ; sauvegarder ou distiller.
- ✗ `XENOS_RECOMP_TRIALS` activé nulle part (Trials refusé) : garder ou retirer les extensions Trials de `xenosrecomp/` (0003-4, code à nous).
- ✗ XenonRecomp (`xexinfo`) encore cloné dans `third_party/` : intégrer ?

## Risques

Lavapipe se fige sur transitions ; exceptions C++ du Dashboard fatales (✗ `RtlUnwind`) ; stubs runtime à auditer ; temps/disque de recompilation d'un jeu.
