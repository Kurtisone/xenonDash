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

Fait 3/12 (`kinect.md` Faits/Vue noire) : calibration complète (code 14, registration réelle par op 16) ; images en mm ✓ ; FIRSTUSE ne plante plus ; PsCam 36 = propriétés caméra ; `rec2`/`rec3` mal cadrés (table, tête hors champ) → rejeu non probant.
⚠ Menu = NUI léger `40000332` sans drapeau squelette 8 : « 0 suivi » au menu peut être normal ; suivi complet = FIRSTUSE (`4000011B`).

Fait 3/12 soir : `rec4`/`rec5` corps entier (`rec5` avec `reginfo.bin`) ; 0 squelette dans dashnui même en complet + calibration complète, en direct et au rejeu (`kinect.md` Vue noire) → mesuré ensuite : segmentation du joueur ✓ (carte 0x4B00/élément, corps entier), 0 squelette en aval ; aucun Resolve par image (150, init), soumission `sub_9E6B1260` ≈29×/image en complet, `921A7850` = PM4 brut (WAIT_REG_MEM + segment) → CAUSE mesurée (nuit 3/12, `kinect.md` Vue noire) : la passe GPU de classification de dashnui est enregistrée à l'init dans 3 tampons de commande (`41142B90`, `41135E30`, `41135F00`, PM4 statique, prédication par bins) rejoués ~26/s par appel asynchrone (11562/11561 → INDIRECT_BUFFER) que le GPU natif n'exécute pas → propositions de parties nulles (`FE74E000`) → candidat rejeté (`9E731750`) → 0 squelette. En cours : exécution native de ces tampons (frontal PM4 → `ngpu_core` Draw/Resolve, crochet `921A7F08`).

Avec le capteur (ordre, fait 3/12) :
1. `kinect_probe calib` → « reg info : 118 octets » (sinon corriger `FetchAlgorithmParam`) ; log dash « calibration servie à dashnui : complète ».
2. Enregistrer `rec4` : capteur ≥ 0,6 m du sol, rien devant, joueur 2-3 m tête+pieds visibles, bras écartés, 20 s (`DASH_KINECT_RECORD=work/kinect/rec4`, `_N=600`) → contrôle `depth_*.bin`/`color_*.bin` + `reginfo.bin`.
3. `DASH_KINECT_REPLAY=rec4` × (défaut, `DASH_KINECT_FIRSTUSE=1`) → ligne `[nui] trame de squelettes`.
Si 0 suivi avec `rec4` : `sub_9E70BFC8`/`sub_9E70B6D0` (VMX128, Ghidra ✗) ; modèles `XamContentOpenFile` (ord 617, lr `921772AC`) ; `NATALDEVICEPACKAGE` synthétique ; PsCam 25/33/35. ✗ squelette simulé.
Hors portée sans audio : commande vocale « Xbox ».
Décisions utilisateur : `dashboards/2.0.13604.0-avatar/generated/` (95 fichiers MS traduits versionnés depuis `6561058`, contraire à la règle) ; archivage forge `xenondash-sdk`.
