# Reprise : état actuel, pièges, prochaine session

Résumé : ce document dit où en est le Dashboard Kinect 13604 natif, les pièges qui font perdre du temps et la prochaine enquête.
Règles et commandes : `CLAUDE.md`. Liste des tâches : `PLAN.md`. Récits datés : `docs/historique/` (archive, ne pas lire sauf besoin).
Sommaire : État, Pièges, Prochaine session, Organisation du dépôt.

## État au 2026-12-01

- AppImage `XenonDash-Kinect.AppImage` (rendu natif, XAM recompilé, éditeur d'avatar recompilé) validée sur le Steam Deck le 27/11 (hub, Guide, profils, clavier virtuel,
  manettes, bibliothèques, Clock, résolution). Corrigés le 1er/12 au soir, à reverifier sur le Deck : gel après la connexion au profil (`XamIsUIActive` = HLE OU export de
  XAM `0x81BFCB8C` +164, `DASH_UIACTIVE_SCENES=1` rétablit l'ancien critère) ; Kinect Tuner des réglages redirigé vers XAM ; présentation Vulkan à attente bornée (Wayland).
- Journaux toujours actifs : `[gel]` (boucle d'attente de `dash.xex`) et `[nui] trame de squelettes` (états des 6 squelettes, à chaque changement et toutes les 60 s).
  Journal du Deck : `~/.local/share/xenondash/logs/`, rapport `XenonDash-Kinect.AppImage --diag`. Résumer un journal : `tools/xd log <fichier>`.
- Kinect : capteur réel servi en natif (pilote hôte, HLE noyau, `dashnui.xex` à 30 i/s, Guide Kinect, Hub, Tuner recompilés) : [kinect.md](kinect.md).
  Kinect Adventures! affiche intro et copyright en mode titre : [jeux.md](jeux.md). Plate-forme Deck (glibc, libstdc++, sysroot, ACL USB) : [technique.md](technique.md).
- Dépôt unique : le runtime est dans `runtime/` (reconstruit seul par `tools/runtime.py`) ; plus de sous-module SDK, de `sdk/` ni de `XD_SDK`. Interfaces : Blades 2.0.1888-6770,
  NXE 7357-9199 (non portée), **Kinect 12611-13604**, Metro 14699-17559 ; `dashboards/2.0.13604.0-xam` est l'unique variante (`main.cpp` pose `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`).
- Ouverts en tête : profil de la seule manette 2 absent du hub ; toast « signed out » absent ; vue Kinect noire (voir plus bas). Détail : PLAN, To-Do.

## Pièges (les plus coûteux ; liste complète dans [banc.md](banc.md))

- **Stubs du runtime** (`REX_EXPORT_STUB`) qui n'écrivent pas leurs sorties : r3 reste « succès » et l'appelant lit des résidus de pile ; chercher d'abord les `STUB` du journal.
  Un prototype faux est pire (`XamLoaderGetDvdTrayState`).
- **Touches** : mappage du Dashboard (`Entrée` = A, `P` = Start, `Tab` = Back) ; avant de conclure à un gel, tester une autre touche.
- **Journaux** : `dash.log` n'est pas stdout (`[ngpu]` va sur stderr) ; demander le FICHIER du Deck, pas un collage. Il s'accumule d'un lancement à l'autre (garder depuis le dernier `dash starting`).
- **Pas de `pgrep -f`/`pkill -f`** : `pkill -9 -x dash` ou PID. Une seule instance de dash (OOM, ~2 Go d'arène, touches envoyées à la mauvaise fenêtre).
- **`banc.py start --data D` modifie D** (pas de copie) : toujours une copie de `work/banc/refs/2.0.13604.0-xam/donnees`.
- **Runtime** : une modification est reconstruite automatiquement ; dans un worktree neuf : `git submodule update --init --recursive` puis les `assets/` du Dashboard
  (copies ou liens physiques : le codegen refuse un lien symbolique vers l'extérieur) ; `tools/xd worktree` le fait.
- Les instrumentations dans `dashboards/*/generated/**` sont perdues à la régénération : le correctif durable va dans `common/src`, `native_gpu` ou `runtime/`.
- Build neuf du Dashboard sans assets importés : « DLL XEX not found: …Guide.AvatarMiniCreator.xex ».
- Lavapipe se fige sur certaines transitions ; RADV sous Xvfb perd sa surface : le banc utilise lavapipe, le reste se teste sur le Deck.

## Prochaine session : le suivi de squelette (Kinect) ne produit aucun joueur

Après trois essais sur le Deck avec le vrai capteur :
- **Non résolu** : la vue Kinect (cadre en bas à droite) reste noire ; dans Kinect Tuner > Hand Tracking, ni vue profondeur verte, ni silhouette, ni mains. Journal `[nui] trame de
  squelettes` : « 0 suivi(s) » pendant 2 min alors que profondeur et couleur arrivent à 30/s sans perte : le suivi invité (`dashnui.xex`) ne produit aucun squelette. Il n'est pas
  établi que le joueur était dans le champ (2,5 à 3 m, corps entier). Cause statique du cadre noir : [kinect.md](kinect.md), « Essai avec une personne ».
- Pistes, non prouvées : requêtes `PsCam` 25, 33, 35, 36 répondues « succès sans données » (`kernel_kinect.cpp`) ; paquet capteur `NATALDEVICEPACKAGE` synthétique (versions 0,
  `audios.bin` vide) ; données d'étalonnage de la profondeur ; fichiers de modèle du suivi chargés par `XamContentOpenFile` (ordinal 617, lr `0x921772AC`) ; format ou échelle des
  images de profondeur remises aux rappels.
- **Enquête** : (1) lister ce que `dashnui.xex` et XAM demandent au capteur avant un squelette (`DASH_KINECT_TRACE=1`, journaux `[kinect]`, Ghidra : [ghidra.md](ghidra.md)) ;
  (2) comparer avec les enregistrements `rec2`/`rec4` (`DASH_KINECT_REPLAY`) : le suivi a-t-il déjà produit un joueur en rejeu ? ; (3) trouver la source des données manquantes
  (réponses PsCam réelles, paquet capteur du Dashboard d'origine) ; (4) corriger fidèlement, sans simuler de squelette. Test final : debout à 2,5-3 m, bras écartés, puis `--diag`
  avec la ligne `[nui] trame de squelettes`.
- Hors de portée tant que l'audio n'est pas fourni : la commande vocale « Xbox » ([kinect.md](kinect.md)).
- À décider par l'utilisateur : `dashboards/2.0.13604.0-avatar/generated/` (95 fichiers de code Microsoft traduit versionnés depuis `148eea1`, contraire à la règle du dépôt) ;
  archivage du dépôt forge `xenondash-sdk`.

## Organisation du dépôt

Une seule branche `main` (= `origin/main`), aucune étiquette, aucun worktree permanent. Travail isolé : `tools/xd worktree <nom>`, puis `tools/xd sync` (fast-forward, poussée,
nettoyage). `.claude/` n'est pas versionné. Les données de l'utilisateur (`work/`, `firmware/`, jeux dans `~/XenonDash`) ne sont jamais dans le dépôt.
