# Reprise

## État (2026-12-01)

- AppImage `XenonDash-Kinect.AppImage` (natif, XAM + éditeur d'avatar recompilés) validée Deck 27/11 : hub, Guide, profils, clavier virtuel, manettes, bibliothèques, Clock, résolution.
- Corrigés 1/12 soir, À REVÉRIFIER Deck : gel post-connexion (`XamIsUIActive` = HLE ∨ export XAM `0x81BFCB8C`+164 ; `DASH_UIACTIVE_SCENES=1` = ancien critère) ; Kinect Tuner des réglages → XAM ; présentation Vulkan à attente bornée (Wayland).
- Journaux toujours actifs : `[gel]` (boucle d'attente `dash.xex`) ; `[nui] trame de squelettes` (états des 6, à chaque changement + /60 s). Deck : `~/.local/share/xenondash/logs/`, rapport `AppImage --diag` ; résumé `tools/xd log f`.
- Kinect natif servi (pilote hôte, HLE noyau, `dashnui` 30 i/s, Guide Kinect, Hub, Tuner recompilés) → `kinect.md`. Kinect Adventures! : intro+copyright → `jeux.md`. Deck (glibc, libstdc++, sysroot, ACL) → `technique.md`.
- Dépôt unique, runtime dans `runtime/` (✗ sous-module SDK, `sdk/`, `XD_SDK`). Interfaces : Blades 1888-6770, NXE 7357-9199 (✗ portée), Kinect 12611-13604, Metro 14699-17559. `2.0.13604.0-xam` unique variante Kinect (`main.cpp` : `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`).
- Ouverts en tête : vue Kinect noire ; profil de la seule manette 2 absent du hub ; toast « signed out » absent. Reste → `PLAN.md`. 17559 : plantage de Clock avec noms de fuseau (`technique.md` Versions).

## ⚠ Pièges majeurs (complet : `banc.md`)

- `REX_EXPORT_STUB` n'écrit pas les sorties, r3 = « succès » → résidus de pile : chercher `STUB` au journal. Prototype faux pire (`XamLoaderGetDvdTrayState`).
- Touches = mappage Dashboard (Entrée=A, P=Start, Tab=Back) : tester une autre touche avant de conclure au gel.
- `dash.log` ≠ stdout (`[ngpu]` = stderr), cumulatif (garder depuis dernier `dash starting`) ; demander le FICHIER.
- ✗ `pgrep -f`/`pkill -f` → `pkill -9 -x dash`/PID. 1 seul dash (~2 Go d'arène, touches vers mauvaise fenêtre).
- `banc.py start --data D` MODIFIE D : passer une copie de `work/banc/refs/2.0.13604.0-xam/donnees`.
- Worktree neuf : sous-modules + `assets/` (copies/hardlinks, symlink externe refusé) = `tools/xd worktree`.
- `dashboards/*/generated/**` régénéré : correctif durable dans `common/src`, `native_gpu`, `runtime/`.
- « DLL XEX not found: …Guide.AvatarMiniCreator.xex » = assets non importés.
- Lavapipe se fige sur certaines transitions ; RADV+Xvfb perd la surface → banc = lavapipe, reste = Deck.

## Prochaine session : squelette Kinect (0 joueur)

Observé (3 essais Deck, capteur réel) : cadre Kinect noir ; Tuner > Hand Tracking sans profondeur/silhouette/mains ; `[nui]` « 0 suivi(s) » 2 min, profondeur+couleur 30/s sans perte → `dashnui` ne produit aucun squelette. ? joueur dans le champ (2,5-3 m, corps entier) non établi. Analyse du cadre noir : `kinect.md` « Vue noire ».

Pistes `?` :
1. `PsCam` 25/33/35/36 → « succès sans données » (`kernel_kinect.cpp`)
2. `NATALDEVICEPACKAGE` synthétique (versions 0, `audios.bin` vide)
3. étalonnage profondeur
4. modèles de suivi chargés par `XamContentOpenFile` (ord 617, lr `0x921772AC`)
5. format/échelle des images de profondeur remises aux rappels
6. suivi complet (`4000011B`) = chemin first use (`DASH_KINECT_FIRSTUSE=1`), qui plante aujourd'hui (SIGSEGV `CompleteRequest`) : le corriger permettrait de tester ce mode.

Enquête : (1) lister ce que `dashnui`+XAM demandent avant un squelette (`DASH_KINECT_TRACE=1`, `[kinect]`, Ghidra) ; (2) rejeu `rec2`/`rec4` (`DASH_KINECT_REPLAY`) : un joueur a-t-il déjà été suivi ? ; (3) source des données manquantes (réponses PsCam réelles, paquet d'origine) ; (4) corriger fidèlement, ✗ squelette simulé. Test final : debout 2,5-3 m bras écartés → `--diag`, ligne `[nui]`.
Hors portée sans audio : commande vocale « Xbox ».
Décisions utilisateur : `dashboards/2.0.13604.0-avatar/generated/` (95 fichiers MS traduits versionnés depuis `148eea1`, contraire à la règle) ; archivage forge `xenondash-sdk`.
