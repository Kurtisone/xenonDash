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
- ✓ Tests runtime 1707/1707 (3/12) : `to_sys`/`from_sys` en 100 ns (ns int64 de libstdc++ débordait avant 1677 : FILETIME nul → 2185), test Depfile (échappement), `vrsqrtefp128` = estimation Xenon (table), pas Xenia exact.
- ~ **Amont ReXGlue v0.12** (`880528c8`, 461 commits après `c94f5eb`, réorganisé) : reprise ciblée décidée 3/12, `git fetch https://github.com/rexglue/rexglue-sdk main:refs/amont/main`.
  - ✓ repris : `a04d6fcf` lock_count BE, `6937495b` fibre d'un autre fil, `56bebb0e` borne NT→steady, `5b8e119e` vue physique brute RW, `8e53fff3` `%n`, `15e5db88` `REX_STUB_RETURN`, `d6315951` journal `RtlRaiseException`, `c901aa7f` `vmaxuw`, `77bbb7d3` `vsl`, `d8a93be7` csr masqué, `b25227b5`/chrono (tests).
  - déjà chez nous : `c9f19382` `02a002f8` `ab61f2e6` `e5b48481` `6319e236` `925a88da` `66660e55`. ✗ applicables (registres non localisés, pas de séries millicode) : `0c304f32` `e8f302da` `d9574f1d` `32195385`.
  - ✓ lot 2 : `a7cae756` (attente multiple inscrite par ticket sur chaque événement : Set+Reset/Pulse pendant `WaitAny` la satisfait ; réécrit pour `PosixCondition<Event>`), `3755349d` (taille d'entrée hôte suivie par écriture/`SetLength`), `dd16b5f4` (lecture/écriture asynchrone `FILE_NO_INTERMEDIATE_BUFFERING` → `STATUS_PENDING`), `4c31c2e9` partiel (routine APC `& ~3`).
  - ✗ écartés : `b5c771f9` (certificat console fabriqué + toute signature acceptée : règle du dépôt) ; `cc6f243c` `7171f7bc` `93f853af` `3821d8a9` + reste de `4c31c2e9` (modèle d'objets/fils v0.12 : `MutantObject`, `title_state`, registre de fils, arrêt coopératif ; chez nous `XMutant`, `Terminate` par signal).
  - ✓ lot 3 (jeux) : `d8dbcd56` `dcbz` = 128 o (mesuré dans dash : pas de 0x80, boucle `92438C14`) ; `cc04cca2` thunk `b setjmp/longjmp` résolu à l'appel (dash : aucun thunk setjmp, neutre) ; `7a60e45c` DeleteFiber de la fibre créée courante (libérait la pile en cours d'usage) → libérée depuis la fibre du fil puis `Exit`.
  - `b5c771f9` inutile : signature console déjà servie par `common/src/kernel_localkey.cpp` (clé locale HMAC).
- ✗ `work/notes/` (hors dépôt, cité par `kinect.md`) : exemplaire unique ; sauvegarder ou distiller.
- ✗ `XENOS_RECOMP_TRIALS` activé nulle part (Trials refusé) : garder ou retirer les extensions Trials de `xenosrecomp/` (0003-4, code à nous).
- ✗ XenonRecomp (`xexinfo`) encore cloné dans `third_party/` : intégrer ?

## Risques

Lavapipe se fige sur transitions ; exceptions C++ du Dashboard fatales (✗ `RtlUnwind`) ; stubs runtime à auditer ; temps/disque de recompilation d'un jeu.
