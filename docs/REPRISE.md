# Reprise

## État (2026-12-07)

- AppImage `out/appimage/XenonDash-Kinect.AppImage` (copie Deck : `~/XenonDash/XenonDash-Kinect-deck.AppImage`, `tools/xd appimage` ; natif, XAM + éditeur d'avatar recompilés) validée Deck 27/11 : hub, Guide, profils, clavier virtuel, manettes, bibliothèques, Clock, résolution.
- Corrigés 1/12 soir, À REVÉRIFIER Deck : gel post-connexion (`XamIsUIActive` = HLE ∨ export XAM `0x81BFCB8C`+164 ; `DASH_UIACTIVE_SCENES=1` = ancien critère) ; Kinect Tuner des réglages → XAM ; présentation Vulkan à attente bornée (Wayland).
- Journaux toujours actifs : `[gel]` (boucle d'attente `dash.xex`) ; `[nui] trame de squelettes` (états des 6, à chaque changement + /60 s). Deck : `~/.local/share/xenondash/logs/`, rapport `AppImage --diag` ; résumé `tools/xd log f`.
- Kinect natif servi (pilote hôte, HLE noyau, `dashnui` 30 i/s, Guide Kinect, Hub, Tuner recompilés) → `kinect.md`. Kinect Adventures! : intro+copyright → `jeux.md`. Deck (glibc, libstdc++, sysroot, ACL) → `technique.md`.
- Dépôt unique, runtime dans `runtime/` (✗ sous-module SDK, `sdk/`, `XD_SDK`). Interfaces : Blades 1888-6770, NXE 7357-9199 (✗ portée), Kinect 12611-13604, Metro 14699-17559. `2.0.13604.0` seule version Kinect (éditeur d'avatar dans `avatar/`) (`main.cpp` : `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`).
- ✓ 4/12 : squelette suivi (état 2) au rejeu `rec4`/`rec5` en FIRSTUSE (`wt-squelette`) ; capteur réel à vérifier.
- Ouverts en tête : geste → Hub ✓ au rejeu 5/12 (`kinect.md` CAUSE 10), Deck à vérifier ; profil de la seule manette 2 absent du hub ; toast « signed out » absent. Reste → `PLAN.md`. 17559 : plantage de Clock avec noms de fuseau (`technique.md` Versions).

## ⚠ Pièges majeurs (complet : `banc.md`)

- `REX_EXPORT_STUB` n'écrit pas les sorties, r3 = « succès » → résidus de pile : chercher `STUB` au journal. Prototype faux pire (`XamLoaderGetDvdTrayState`).
- Touches = mappage Dashboard (Entrée=A, P=Start, Tab=Back) : tester une autre touche avant de conclure au gel.
- `dash.log` ≠ stdout (`[ngpu]` = stderr), cumulatif (garder depuis dernier `dash starting`) ; demander le FICHIER.
- ✗ `pgrep -f`/`pkill -f` → `pkill -9 -x dash`/PID. 1 seul dash (~2 Go d'arène, touches vers mauvaise fenêtre).
- `banc.py start --data D` MODIFIE D : passer une copie de `work/banc/refs/2.0.13604.0/donnees`.
- Worktree neuf : sous-modules + `assets/` (copies/hardlinks, symlink externe refusé) = `tools/xd worktree`.
- `dashboards/*/generated/**` régénéré : correctif durable dans `common/src`, `native_gpu`, `runtime/`.
- « DLL XEX not found: …Guide.AvatarMiniCreator.xex » = assets non importés.
- Lavapipe se fige sur certaines transitions ; RADV+Xvfb perd la surface → banc = lavapipe, reste = Deck.

## Prochaine session : Kinect au capteur réel / Deck

Chaîne squelette ✓ au rejeu (`rec4`/`rec5`/`rec6`) : CAUSES 1-11, corrigés, variables → `kinect.md` « Vue noire », « Variables ». ⚠ Menu = NUI léger `40000332` ; suivi complet = FIRSTUSE `4000011B`.
Ouverts (ordre) :
1. Coucou → Hub ✓ rejeu, ✗ Deck 5/12 (icône « wave » sans validation) : cadence NUI Deck 9,4-11,3 squelettes/s (25-31 ms/tampon, `5a9a08fd`), objectif ≤ 11 ms/tampon ; gains banc (dessins 9,65 → 5,0 ms, conversion 4,1 → 1,6 ms) à mesurer Deck (`DASH_NGPU_DIAG=1`, ligne `[nui] cadence`).
2. Tuner : angle ✓, image/silhouette/suivi ✗ (texture k_16 linéaire) → `kinect.md`.
3. Sign in Kinect vide (émetteur du message XUI de la scène ✗) → `kinect.md`.
4. OOBE FIRSTUSE insensible aux touches : `dash.{NuiFirstUse,natalpregame,firstuse}.xex` ✓ construits 7/12, ✗ jamais chargés (déclencheur `sub_92170DC0` non atteint) ; touche bien livrée au bouton Continue `10159`, mais focus hors de la scène à 3 boutons `40063150` ⇒ ✗ qui pose son focus initial. Mesures gdb, adresses → `kinect.md` « OOBE ».
5. Retours Deck 6/12 (KA recompilé à chaque lancement, tuiles Hub, calibration audio) → `PLAN.md` ; lire le journal Deck avant toute hypothèse.

Capteur : `kinect_probe calib` ; dash `DASH_KINECT_FIRSTUSE=1`, joueur 2-3 m corps entier, bras écartés → `[nui] trame de squelettes` ; Deck : AppImage reconstruite.
Décisions utilisateur : `dashboards/2.0.13604.0/avatar/generated/` (95 fichiers MS traduits versionnés depuis `6561058`) ; archivage forge `xenondash-sdk`.
