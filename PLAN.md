# Plan

But : 1 version/interface, la plus récente (Blades 6770, Kinect 13604, Metro 17559), natif (D3D + XAM recompilés), AppImage, lance des jeux recompilés. Front : Kinect ; Blades/Metro reportés (demande utilisateur). Récit : `docs/historique/plan-2026-12.md`.

## Décisions

- Runtime ReXGlue dérivé `runtime/` ; XAM recompilé si `xam.xex` complet, sinon HLE (6770).
- GPU natif (`ngpu_core`) ; jeu sans rendu natif = refusé ; Xenia/`xenos` = oracle.
- Lecteur optique vide et muet (simulation supprimée) ; jeux via `~/XenonDash/Games`.
- GPL-3.0 ; binaires recompilés = usage perso, jamais publiés.

## Phases

✓ P0 multi-versions, P1 STFS, P2 chaîne de portage, P5 lancement jeux, P6 AppImage, P7 natif Kinect. ~✓ P4 XAM recompilé, P8 recompilation à la demande. P3 Blades : partiel, reporté.

## To-Do Kinect 13604 (priorité ; ~ = en cours/à vérifier Deck)

- ~ **Squelette** : « 0 suivi(s) », vue noire, Hand Tracking → `REPRISE.md`.
- ✗ **SIGSEGV `DASH_KINECT_FIRSTUSE=1`** (`CompleteRequest`, `kernel_kinect.cpp`) : bloque le test du suivi complet.
- ~ **Deck, AppImage 1/12** : gel post-connexion, Kinect Tuner réglages, accès USB ACL → valider Mode Bureau + Mode Jeu.
- ~ **Avatar** : `AvatarEditor.xex` recompilé, ✓ banc, à vérifier Deck. Reste : Marketplace, branches `0x920E7EC0`/`0x92231D1C`, Family Settings, profil de la seule manette 2, icônes de grilles (`xam_recompile.md`).
- ✗ **Toast « signed out »** : déconnexion hors de l'étape XAM qui met le toast en file ; chercher autre chemin (pas dans `XN_`).
- ✗ **UI Xbox** : bouton Achievements du hub ; texte de boîte figé (`XuiTextElementSetText`) ; `XamIsUIActive` encore HLE pour relances de la boîte résolution.
- ✗ **Profil** : `XamUserReadProfileSettings(Ex)`/`Write` → XAM (image joueur disparaît).
- ✗ **Succès** débloqués par un titre, notifications `XN_`.
- ✗ **Résolutions** : mode annoncé, rendu reste 1280x720 (32:9 reporté).
- ✗ **Médias** : lecture ; sources Computer/Portable Device/Current Disc ; lecteur réel `\Device\CdRom0`.
- ~ **Jeux** : Kinect Adventures! intro+copyright (menu attend joueur suivi) ; Trials Fusion image noire ; Crackdown (recette dédiée) ; ISO/GOD réels.
- ✗ **Audio Kinect** (micros, voix « Xbox ») : sans firmware `audios.bin` servi (`kinect.md`).

## Entretien

- ✗ `xd build` en arbre neuf : édition de liens en échec (`__imp__sub_92300258`) tant que `tools/regen_xam_modules.py` n’a pas tourné ; le lancer si `generated/inputs.sha256` absent.
- ✗ `xd run` depuis un worktree : cherche la capture sous la copie principale, `banc.py` l’écrit dans le worktree (`--out` ignoré).
- ⚠ `dashboards/2.0.13604.0-xam/assets/sep/` ABSENT de la copie principale (constaté 2/12) : `xd build` neuf impossible ; 5 XEX à recopier (source : `20352400/` de la MAJ ou `SystemExtPartition/20352400/` des données importées).
- ✗ **Décision utilisateur** : `dashboards/2.0.13604.0-avatar/generated/` (95 fichiers MS traduits versionnés) ; purge d'historique = force-push.
- ✗ Tests runtime : 7 échecs/1707 (1/12) à corriger ou marquer.
- ✗ À la prochaine modif de `runtime/` : 2 commentaires citent `xam_13604_compilation.md` (→ `xam_recompile.md`).
- ✗ `work/notes/` (hors dépôt, cité par `kinect.md`) : exemplaire unique ; sauvegarder ou distiller.
- ✗ `XENOS_RECOMP_TRIALS` activé nulle part (Trials refusé) : garder ou retirer les extensions Trials de `xenosrecomp/` (0003-4, code à nous).
- ✗ XenonRecomp (`xexinfo`) encore cloné dans `third_party/` : intégrer ?

## Risques

Lavapipe se fige sur transitions ; exceptions C++ du Dashboard fatales (✗ `RtlUnwind`) ; stubs runtime à auditer ; temps/disque de recompilation d'un jeu.
