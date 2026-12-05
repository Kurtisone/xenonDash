# Reprise

## État (2026-12-04)

- AppImage `XenonDash-Kinect.AppImage` (natif, XAM + éditeur d'avatar recompilés) validée Deck 27/11 : hub, Guide, profils, clavier virtuel, manettes, bibliothèques, Clock, résolution.
- Corrigés 1/12 soir, À REVÉRIFIER Deck : gel post-connexion (`XamIsUIActive` = HLE ∨ export XAM `0x81BFCB8C`+164 ; `DASH_UIACTIVE_SCENES=1` = ancien critère) ; Kinect Tuner des réglages → XAM ; présentation Vulkan à attente bornée (Wayland).
- Journaux toujours actifs : `[gel]` (boucle d'attente `dash.xex`) ; `[nui] trame de squelettes` (états des 6, à chaque changement + /60 s). Deck : `~/.local/share/xenondash/logs/`, rapport `AppImage --diag` ; résumé `tools/xd log f`.
- Kinect natif servi (pilote hôte, HLE noyau, `dashnui` 30 i/s, Guide Kinect, Hub, Tuner recompilés) → `kinect.md`. Kinect Adventures! : intro+copyright → `jeux.md`. Deck (glibc, libstdc++, sysroot, ACL) → `technique.md`.
- Dépôt unique, runtime dans `runtime/` (✗ sous-module SDK, `sdk/`, `XD_SDK`). Interfaces : Blades 1888-6770, NXE 7357-9199 (✗ portée), Kinect 12611-13604, Metro 14699-17559. `2.0.13604.0-xam` unique variante Kinect (`main.cpp` : `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`).
- ✓ 4/12 : squelette suivi (état 2) au rejeu `rec4`/`rec5` en FIRSTUSE (`wt-squelette`) ; capteur réel à vérifier.
- Ouverts en tête : geste → Hub ✓ au rejeu 5/12 (`kinect.md` CAUSE 10), Deck à vérifier ; profil de la seule manette 2 absent du hub ; toast « signed out » absent. Reste → `PLAN.md`. 17559 : plantage de Clock avec noms de fuseau (`technique.md` Versions).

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

## Prochaine session : squelette Kinect au capteur réel

Observé (3 essais Deck, capteur réel) : cadre Kinect noir ; Tuner > Hand Tracking sans profondeur/silhouette/mains ; `[nui]` « 0 suivi(s) » 2 min, profondeur+couleur 30/s sans perte → `dashnui` ne produit aucun squelette. ? joueur dans le champ (2,5-3 m, corps entier) non établi. Analyse du cadre noir : `kinect.md` « Vue noire ».

Fait 3/12 (`kinect.md` Faits/Vue noire) : calibration complète (code 14, registration réelle par op 16) ; images en mm ✓ ; FIRSTUSE ne plante plus ; PsCam 36 = propriétés caméra ; `rec2`/`rec3` mal cadrés (table, tête hors champ) → rejeu non probant.
⚠ Menu = NUI léger `40000332` sans drapeau squelette 8 : « 0 suivi » au menu peut être normal ; suivi complet = FIRSTUSE (`4000011B`).

Fait 3/12 soir : `rec4`/`rec5` corps entier (`rec5` avec `reginfo.bin`) ; 0 squelette dans dashnui même en complet + calibration complète, en direct et au rejeu (`kinect.md` Vue noire) → mesuré ensuite : segmentation du joueur ✓ (carte 0x4B00/élément, corps entier), 0 squelette en aval ; aucun Resolve par image (150, init), soumission `sub_9E6B1260` ≈29×/image en complet, `921A7850` = PM4 brut (WAIT_REG_MEM + segment) → CAUSE mesurée (nuit 3/12, `kinect.md` Vue noire) : la passe GPU de classification de dashnui est enregistrée à l'init dans 3 tampons de commande (`41142B90`, `41135E30`, `41135F00`, PM4 statique, prédication par bins) rejoués ~26/s par appel asynchrone (11562/11561 → INDIRECT_BUFFER) que le GPU natif n'exécute pas → propositions de parties nulles (`FE74E000`) → candidat rejeté (`9E731750`) → 0 squelette. En cours : exécution native de ces tampons (frontal PM4 → `ngpu_core` Draw/Resolve, crochet `921A7F08`).

Fait 4/12 (branche `wt-squelette`, banc `rec5` rejeu complet, `$CLAUDE_JOB_DIR/tmp/cycle2.sh`) : tampons exécutés nativement (`ExecuteNuiCommandBuffer`, `native_gpu/src/front_profile.cpp`) ; 3 tampons/image : petit (export profondeur + masque joueur DXT3A_AS_1_1_1_1), intermédiaire (forêt de décision → classes 640×240), grand (parties du corps : centroïdes, pyramide 57 copies → copie 55 `1E74E000` 32×4 lue par le CPU). Corrigés ✓, chacun mesuré :
- copie vers format 61 : pas/hauteur en blocs ×4 ; cible 8888 relue en ordre mémoire (Resolve mode 3 = bgra) → rouge/bleu rétablis (61 et 8888 avec bit 24 de `RB_COPY_DEST_INFO`) ;
- `Renderer::ForgetResolved` : copie PM4 réécrite en mémoire → texture résolue hôte retirée (sinon forêt sur la cible 8888 brute) ;
- `PA_CL_CLIP_CNTL` bit 16 : sans découpage (rectangles à drapeau z : v0 0, v1/v2 1, 4ᵉ 2 → découpés) ;
- fetch `stacked` (mot 1 bit 10, couches mot 2 bits 26-31) : tableau 2D → texture 3D hôte ;
- cibles MRT non exportées par le PS (Location du SPIR-V) → masque d'écriture 0 ; tuiles EDRAM des cibles 1-3 attribuées (`TrackEdram` ne suivait que 0 → BodyPartClear effaçait les centroïdes).
Fait 4/12 soir, 3 causes en chaîne (chacune mesurée, capture regardée ; `kinect.md` « Vue noire ») :
- XenosRecomp perdait le décalage des fetchs 3D (4 couches d'une 2D empilée lues à la couche 0) → pyramide nulle (`xenosrecomp/ORIGIN.md` 0013) ;
- masques `DXT3A_AS_1_1_1_1` écrits par copie : rouge = bit 0 du quartet (VS `DF517706E3D0D1F2` les relit en 16_16_16_16 entiers) → un triangle sur deux éliminé (`MarkLowRedMask`) ;
- alias EDRAM couleur → stencil : moitiés de 40 échantillons de chaque tuile de 80 échangées (`AliasColorToDepth`) → forêt écrite sur des colonnes fausses.
Résultat : `rec5` suivi < 1 s (2/2), tenu jusqu'au rebouclage (~56 s, reprise 0,5 s) ; `rec4` suivi à 19 s ; banc visuel 10/10.
✓ Chemin utilisateur corrigé (4/12 soir) : la génération ne posait pas `XENOS_RECOMP_NGPU` → 0 suivi hors jeu retraduit à la main ; `dashnui.xex` traduit en mode NGPU, `SHADER_VERSION` 3 → régénération automatique (vérifiée sur copie des données). Banc : `DASH_NGPU_SHADERS=<dossier retraduit>` tant que l'instantané `refs` est ancien.
Fait 4/12 nuit (`kinect.md` CAUSE 5, relais, Menu) : FIRSTUSE noir = fronts ngpu saturés (2 → 4) → OOBE Welcome affichée, suivi ✓ ; rappels GPU de dashnui retenus jusqu'au kick (tampons plus exécutés sur le fil principal de dash).
Fait 5/12 (`kinect.md` CAUSE 6) : menu léger, 0 joueur = trame profondeur+joueur de dashnui jamais recopiée (2ᵉ plage de cohérence sautée, emplacements 1-3 hors plage statique) → recopie PM4 corrigée : suivi au menu léger ✓ (rejeu `rec5`, icône main, 2 points mains dans le cadre).
Reste : (1) menu : geste → Hub ✓ rejeu `rec6` (horodatage PsCam, `kinect.md` CAUSE 10), Deck 5/12 ✗ (icône « wave », pas de validation ; cadence des squelettes ? → ligne `[nui] cadence`) ; ré-acquisition lente au rejeu (~14 s perdu / 30 s) ; fluidité ~35 i/s avec ou sans passes du cadre (`DASH_NGPU_D3DEXPORT=0` mesuré Deck 5/12 : synchronisations écartées) ; Deck `DASH_NGPU_DIAG=1` : rendu 0,13 ms, copie 0,8 ms, `present_ms` 18,7 (FIFO, 32 i/s) ; `DASH_NGPU_IMMEDIATE=1` : même ~33 i/s, mains perdues → ✗ ; NUI cadencé par `Present` de dash (`kinect.md` CAUSE 11) : priorité = i/s de dash sur Deck ; conversion CPU corrigée → Deck 59,4 i/s ✓ ; NUI toujours 4,4-6,5/s : relais `native-gpu-call` saturé (Deck 70 ms/tampon, 1 attente GPU par copie) → relectures différées (23 → 9,7 attentes) : Deck 48 ms/tampon, 6,4 squelettes/s, coucou ✗ ; conversion 16F directe : Deck 38,6 ms/tampon (attentes GPU 11,4 = 6,9 ms, dessins 15,5 ms, conversion 4,0 ms), 7,7 squelettes/s, coucou ✗ → Deck 25-31 ms/tampon, 9,4-11,3 squelettes/s (5a9a08fd), coucou ✗ ; objectif ≤ 11 ms (30/s) : dépavage, textures sur place, alias GPU, conversions par tables (banc dessins 9,65 → 5,0, conversion 4,1 → 1,6 ms, `kinect.md`) → Deck à mesurer ; reste 9,7 attentes GPU/tampon (copies relues) ; capteur Deck 5/12 : moteur ✓, LED → vert ✓, arrêt à la sortie ✓ ; Tuner : angle ✓, image/silhouette/suivi ✗ (« No player detected », `kinect.md`) → trames ✓ jusqu'au rappel du Tuner (~6/s, image non vide), affichage de la texture k_16 linéaire ✗, suivi complet ? (`kinect.md`) ; données de lancement XAM → dash ✓ ; reste ~10 attentes (passes chaînées : échantillonner la texture hôte résolue au lieu de la mémoire invitée ?) ; `DASH_KINECT_FULL=1` devenu inutile ? ; bit Argon 0x1000 = borne (`Dash.Kiosk.lex`), ✗ ; cadre Kinect ✓ 5/12 (scène en profondeur, `kinect.md` CAUSES 7-9 ; données utilisateur : shaders régénérés par `SHADER_VERSION` 4) ; (2) OOBE FIRSTUSE insensible aux touches (« Continue » grisé), `dash.NuiFirstUse.xex`/`dash.natalpregame.xex` ✗ recompilés ; 4ᵉ sommet des rectangles calculé avant le VS (NaN sur v0) ; coût du suivi sur Deck non mesuré ; lavapipe : 3,6 images NUI/s.
Diagnostics (env) : `DASH_NGPU_NUICMDLOG=2` + `DASH_NGPU_NUICMDAT=150` + `DASH_NGPU_NUIDRAWREAD=1` (trace seulement si un joueur est détecté), `DASH_NGPU_NUIDUMP=dossier`, `DASH_NGPU_TEXSTAT=adresse`, `DASH_NGPU_ALIASLOG` ; mémoire physique : `/proc/<pid>/mem` à `100000000+A0000000+phys` (⚠ fenêtre `E0000000` décalée de 0x1000).

Avec le capteur : `kinect_probe calib` → « reg info : 118 octets » ; dash avec `DASH_KINECT_FIRSTUSE=1`, joueur 2-3 m corps entier, bras écartés → ligne `[nui] trame de squelettes` ; Deck : AppImage reconstruite.
Hors portée sans audio : commande vocale « Xbox ».
Décisions utilisateur : `dashboards/2.0.13604.0-avatar/generated/` (95 fichiers MS traduits versionnés depuis `6561058`, contraire à la règle) ; archivage forge `xenondash-sdk`.
