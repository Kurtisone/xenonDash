# Kinect natif (13604)

Capteur 1414 (cam `045e:02ae`, moteur `02b0`, audio `02ad`), depuis 28/11. Notes hors dépôt `work/notes/{kinect_pscam,dashnui,kernel_kinect,dashnui_recomp,nui_gpu,nui_calib,nui_skel,nui_modules,nui_hub}.md`.

## Architecture

Console : pilote caméra = noyau ; XAM gère (présence, version, FW, calib, moteur, LED) ; NUI = `dashnui.xex` (flux, sol, squelette GPU, voix, identité) chargé par dash ; Hub `dash.nuihub`, `NuiFirstUse`, `nuihud`.

| couche | fichier | rôle |
|---|---|---|
| hôte | `common/src/kinect/kinect_host.{h,cpp}` | libusb : PS1080, registres, depth 11 bits + Bayer 640x480@30, moteur, LED, accéléro, hotplug |
| HLE | `common/src/kernel_kinect.cpp` | `UsbdGetNatal*`, `UsbdNatalHubRegisterNotificationCallback`, `PsCam/Detroit/McaDeviceRequest` |
| imports | `kernel_nui_imports.cpp`, `src_xui/dashnui_*_imports.cpp` | manquants + 100 ordinaux D3D de dash |
| module | manifeste | `9E490000`, table `85000000`, `assets/sep/dashnui.xex` |
| rendu | `front_profile.cpp`, `renderer.cpp` | front D3D dashnui, 41 shaders (patch 0011), Resolve relus en mémoire invitée |

SÉCURITÉ : aucune écriture flash/FW/persistant vers le capteur (PsCam 19 ops 13/14/15/17 simulés, flash vide en RAM, `NATALDEVICEPACKAGE` synthétique, versions « à jour »). Matériel : registres de flux, lecture params fixes (op 04) et registration (op 16 id 40), état/accéléro, tilt ±27°, LED.

## Faits

- XAM FSM `819DAAE8` (état `81C2B2A4`), prêt = 12 (~5,5 s) ; `XamNuiIsDeviceReady` = bit1 `81C2B2AC`. État 1 attend chaîne MAJ (flag `81BFD1A0` posé par HLE). Rappels d'arrivée appelés après enregistrement.
- PsCam : mot0=code ; `103` async (`cb(bloc,statut)` invité). Code 0 état (8 XAM ; 2 dashnui démarré ; 4 = dashnui abandonne). Code 5 : 2×4 buffers physiques (depth `96000` u16 BE, Bayer `4B000`). Code 11 : calib depuis params réels (PS1080 op 04, RO).
- Detroit `F0410` : accéléro int16 BE +8/+14/+20 ; angle=atan2(az,ay). Auto-tilt -25° tant que sol inconnu puis 0°.
- dash charge dashnui via `XdfLoadXexFromCache` si `GetExperienceMode()&2` ; NUIPACK (`FFFE07DF00000008`, `database.gmsodf`, `hands.gmsodf`) monté par XAM ; `LDIDecompress` 1 LZX/handle (`xam_kernel_stubs.cpp`).
- Calibration (`sub_9E6AFEF8`) : code 13 +4 ≥ 5 ∧ +5 ≠ 0 → complète `sub_9E6AF900` (code 14), sinon simple `sub_9E6AF6D8` (code 11 : 12 réels nuls, `f2`=1 ?). Bloc 14 : +08 `reg_info` PS1080 (29 int32 BE, ordre OpenKinect ; dx/dy_start 19 bits, dérivées 21, ordre 3 27), +1088 ZPD, +1090 ZPPS, +1098 u16 1280, +109A u16 10, +10A0 0,375, +10A8 dcmos_rcmos (rôles 1280/10/0,375 `?`, formule OpenNI `depth_to_rgb_shift`) → tables `[9E7F80F0]` (mm → décalage RGB ×16, 0x2000), `[9E7F8128]` (< 4000 mm sinon 8000 ; jamais rempli en simple), flottants `9E7F80A0/80C8` (lus par `sub_9E6A9A10` profondeur→couleur, `sub_9E70BA48` par image). Table indexée par mm → images profondeur en mm ✓ (statique).
- Registration hôte : opcode 16 {40, 0, 1, 30, 0} → 2+116 o (`FetchRegInfoRaw` ; ancien op 40 → « 02 00 ») `?` matériel. Complète servie seulement si lue (capteur, ou `reginfo.bin` au rejeu ; l'enregistrement l'écrit) ; `DASH_KINECT_FULLCAL=0|1` force.
- PsCam 36 (`sub_9E6A8088/8518`) = propriétés caméra (enregistrements 0xBC/flux, +1C &F, +4C..+58, +5C) ; 5 appels à l'entrée FIRSTUSE.
- Contexte `XamGet/SetDashContext` (`81BFE098`). Menu console configurée : NUI léger (`40000332`) ; suivi complet `4000011B` = first use (contexte 3).

## Vue noire / squelette

- Boucle NUI dash (`92171C88`→`921774C8`) demande les images seulement si `NuiSkeletonGetNextFrame` réussit. `92171EE8` choisit complet si `[929694A0]` (I2C SMC cmd 11, dev 90, reg 3, `92177A40`, tenté si `XboxHardwareInfo.Flags&F0000000`) ET `Flags&1000` (Argon, `HalGetNotedArgonErrors`) ; sinon (Fat, réf utilisateur) léger = normal. `[92969498]` = OOBE à faire (`DASH_KINECT_FIRSTUSE=1`).
- Mesuré léger : `NuiSkeletonTrackingEnable(…,2)` (`92177218`) accepté ; suivi `[9E7F5F6C]`=1, capteur `[9E7F5700]`=1 ; avant relais : événement `9E7F5F70` jamais signalé → `GetNextFrame` (`9E6A4AE0`) `8000000A` → texture `929BD2AC` nulle. Chaîne `9E6B1EA0`, publication `9E6A4478/9E6A4510`.
- ✓ corrigé 29/11 : chaîne enchaînée par `D3DDevice::InsertCallback` (`921989F0`, 2/image : `9E6B0F80` différé, `9E6AC2F8` immédiat) jamais exécuté par GPU nul → relais `null_gpu.cpp` (`native-gpu-callbacks`, ordre d'insertion ; `DASH_NGPU_GPUCALLBACKS=0`). → trames signalées, images 30/s, ~28 msg `2B002`/s à XAM (rejeu `rec3`).
- ✗ Reste : cadre noir, tampon silhouette (pool 1 type 5 `BD1E0000` 320x240) jamais écrit (rédacteur ? ; oracle noir aussi) ; capteur réel Deck (avant le 4/12 soir) : 0 squelette suivi.
- ✓ `DASH_KINECT_FIRSTUSE=1` + relais : SIGSEGV disparu (3/3 vivants 45-60 s, 3/12, rejeu `rec3`) ; capture OOBE noire (lavapipe ?).
- Mesuré 3/12, rejeu `rec3` : léger/FIRSTUSE × calibration simple/complète (registration nulle) → « 0 suivi(s) » dans les 4, sans plantage.
- Boucle `sub_9E6B1EA0` : attend `9E7F56CC` (image ; compte `[9E7F8240]` 30/s) / `56DC` (fin GPU ; créneaux `[824C]/[8250]` alternent) / `56EC` (raz). `[9E7F823C]` = éléments remplacés/libérés, ✗ compteur d'images (figé à 6-7 normal).
- Moteurs (`NuipInitialize`) : drapeau `8|1` → complet `[56A8]=1` (`sub_9E70B5B8`) ; `0x200` (léger `40000332`) → `[56AC]=1` (`sub_9E6AE178`, `sub_9E6BBCC8`, `sub_9E70B938`), par image `sub_9E6BC028(sol [86E4|86EC] selon [5708], [param_2+0x14]+48, trame)`. Appel dans `sub_9E6AED80` (VMX128, Ghidra tronqué : lire `generated/dash/dashnui/dash_recomp.8.cpp`). Ni l'un ni l'autre → publication sans calcul.
- Trame publiée : `9E7F5FB0`+n·`0xAE0` (statut `5F90`+n·`0xAE0`, index `5F88/5F8C`), 0x30 + 6×448 ; n° (+8) croît 30/s, drapeaux (+12) 4. `sub_9E6B2FA8` → `NuipBuildXamNuiFrameData`(trame, textures verrouillées 10500/10501) → XAM `2B002`. ⚠ trame vue par dash.xex (`0x9296A410`, `[nui]`) ≠ trame dashnui : en-tête figé (5, 0, `4EBE`) ; mesurer dans dashnui.
- Mesuré 3/12, 12 états dashnui (`5FE0`+448·i, `6AC0`+448·i) = 0 tout du long : rejeu `rec4` léger (mm et `DASH_KINECT_DEPTH=raw`), rejeu `rec4` FIRSTUSE (`4000011B`, `[56A8]=1`, plan du sol valide 0,75 m), capteur réel FIRSTUSE + calibration complète (code 14, registration lue) = `rec5`. Joueur corps entier vérifié sur images (`rec4` 30-50 s ; `rec5` 60 s, gestes). → entrée des deux moteurs fautive `?` : partie GPU (pyramide de Resolve relus, export mémoire PS `980AE518` non exécuté, formats 61/2 : `ngpu_core.md`), ✗ cadrage/calibration.
- Soumission GPU par image `sub_9E6B1260` : ord 11563 (`92199198`, reg `E00`/`E40`←1), 11108 (`9218DD80`, PM4 `C0004600` EVENT_WRITE), `InsertCallback` différé, 10771 (`9219CCA8`), **11562 (`921A7850`) ×1 léger / ×5 complet** (+11561), `sub_9E6AC350`, `InsertCallback` immédiat, kick 10780 (`92198738` → `sub_92198630`, segment `+2A9C`, écriture `+30`) → `[56FC]`. Mesuré `rec5` complet : `sub_9E6B1260` ~860/s (≈29/image ; léger ≈1,8) ; Resolve dashnui 150 au total, tous à l'init (`DASH_NGPU_NUITRACE`). `921A7850` : enregistrement de 0x80 o (table `+BD6`), jeton `0xD123xxxx`, PM4 brut WAIT_REG_MEM (`C0043C00`, regs `57A/57B`, `0xBADD00D`), `0x5A`, `0x60`, puis `sub_92197FA8` (même soumission de segment que le kick). Autres : 11109/11110 = Lock/Unlock texture (`921906A0`, `9218F388`→`92198F30`), 11503 = vidage cache, 11119 = lecture `+35F0`.
- ✓ CAUSE (mesuré 3/12 nuit, `rec5` complet, gdb + `/proc/<pid>/mem`) : passe de classification GPU de dashnui enregistrée UNE fois à l'init (`sub_9E70CE08` : 11081 `9218E148` = 2e périphérique d'enregistrement `41147A80` (`+2ABC|=0x80`), 11083 `921A7080` = début d'enregistrement, `9E724410`→`9E719178`→`9E72B9C0`→`9E726518`/`9E7277D8`/`9E728F90` = pyramide 640×240→96×32, 10775 `9218DC48` = fin) puis REJOUÉE par image en appel asynchrone : 11562 `921A7850` réserve un créneau (jeton `D123xxxx`, WAIT_REG_MEM, table `+5EA8` 0x80 o), 11561 `921A7F08`(dev, jeton, tampon, sélecteur) y écrit `SET_BIN_SELECT_HI`=sélecteur + INDIRECT_BUFFER `C0013F00` vers les segments du tampon (liste `+74` : {suivant, n, (taille, adresse)…}). Producteur : rappel GPU `9E6B0F80` (10792) : `rec[1]`=`[9E7F880C]` si trame prise dans `[9E7F8244]`, `rec[2]`=drapeaux (entrée de file `+18`), `rec[7]`=`[9E7F8198]+B4` si drapeau 0x20 ; enregistrements `G+2BCC+0x28·n` (G=`9E7F56A0`, n=`[G+2C94]` mod 5), fixup quand `+24` atteint 2 (`9E6AC350`). Mesuré ~26/s : 11561(`41142B90`, sél. 0x28), (`41135E30`, 0), (`41135F00`, 0) ; ~1850/s avec tampon nul (créneaux vides). Tampons PM4 statiques (0 mot modifié en 2 s) : `41142B90` seg. `1DBAD000` 1017 mots (12 draws, 6 EVENT_WRITE, 18 chargements de shader), `41135E30` seg. `1EF99000` 4417 mots (40 draws), `41135F00` seg. `1EF8D000` 7793 mots (88 draws, 120 EVENT_WRITE) ; prédication SET_BIN_MASK_LO/HI ; copies EDRAM `RB_MODECONTROL`(2208)=6 + `RB_COPY_*` 2318-2320 ; CP_COHER 0A2F/0A31. Le GPU natif (façade D3D) exécute ces draws une fois à l'enregistrement (150 Resolve de l'init), jamais les INDIRECT_BUFFER → sorties nulles.
- Chaîne aval mesurée : propositions de parties lues par `9E72D6D8` (adresses pavées 32×32) dans `[obj+1A6C]`=`FE74E000` (256 Kio, 100 % nuls) → `9E71F910` (`9E70B430`(partie) score `+0xC` > `[9E496CF0]`) → 31 listes de parties vides (`slot+59C+1F0·p`, compte à −0x20) → `9E71B7A0` c[0..9]=0 → `9E731750` rend 0 (rejet `c[0]<1` ; seuils `c[4]>26`, `c[2]>40`, `c[7]>40`) → `9E731F78` remet `res+B8`=0 → `9E723970` n'appelle jamais l'ajustement `9E722838` → `9E6A41B8` ne publie rien → 0 squelette. Candidat pourtant présent : `9E7F8360` (résultat) `+30` centroïde (−0,04 ; −0,17 ; 2,14 m), ID `0xF75`, moteur lourd `9E70BFC8` propose `res+B8`=2 avec créneau `+D0` tournant 1→6. `DASH_NGPU_PM4LOG` (`native_gpu/src/pm4_diag.cpp`, crochet `92197FA8`, lecture seule) : segments de l'anneau, dev unique `40002200`.
- Profil `perf record -e cpu-clock:u -p <pid>` (`rec5`, complet) : orchestrateur `sub_9E716568` (VMX à l'entrée, Ghidra ✗) : boucle 480 lignes × 80 (structure par pixel : +4 profondeur, +12 joueur comparé à `r28`, +14 drapeaux, < 3999 mm, fenêtre ±300) → `9E70EE48`, `9E711238` (0,66 %), `9E710F88` (0,94 %), puis étapes toujours appelées `9E70EF30` (2,3 %), `9E7109A0`, `9E7144D8` (→ `9E7123C8` 1,1 %) ; si `9E7144D8` rend 0 → `9E712070` (raz) et `[r18]=-1`. Tests `cmplwi …,10000` = compteurs de profilage (raz des stats), ✗ budget de temps. Sous-arbres `9E7109A0`→`9E70F748`…, `9E7143B0` jamais échantillonnés. (`9E7144D8`/`9E7123C8` rendent 1 sur 152 images : pas en cause).
- Audit VMX128 (codegen `runtime/src/codegen/builders/vector.cpp` vs sémantique Xenia `ppc_emit_altivec.cc`) : ✓ `vpermwi128`, `vrlimi128`, `vsel`, `vspltw`, `vmrghw/lw`, `vcmpequh`, `vcmpgtfp`, `vnmsubfp`, `vcsxwfp128`, `vrefp`, `vmsum3/4fp128`, `vpkuwum`, `vslw`. Non couverts par les tests runtime : `vmulfp128 lvlx128 vspltw128 vnmsubfp vcmpgtfp128 vspltisw128 vcsxwfp128 vcmpequh stvewx128 vmrghw128 vmrglw128 vsel128 vsldoi128 vrefp`. Restent à vérifier : `lvlx128`, `stvewx128`, `vupkd3d128`, `vrsqrtefp128`, `vcmpeqfp128.` (CR6).
- Complet par image (`sub_9E6B1C90`) : `sub_9E70B538(profondeur [+110]+100, …, sortie [[9E7F8198]+70]+[+11C])` → `sub_9E70C830` → `sub_9E70BFC8` : CPU seul en appels directs (40 fonctions ; imports = chaînes Rtl*), aucun site de Resolve atteint. Objet `[9E7FAAA0]` (nul) = seulement notifications début/fin (640×480, phases 0/1/3) : instrumentation `?`, pas la cause.
- Mesuré 3/12 (`rec5`, complet, lecture `/proc/<pid>/mem` avec `LD_PRELOAD` `prctl(PR_SET_PTRACER)`) : `[[9E7F8198]+70]` + `[élément+11C]` = cartes de 0x4B00 o (1 par élément, vidées par 11503) = profondeur du joueur seul, u16 BE, fond 0, 1-2752 (✓ échelle : torse brut 922 ≈ 2 m, fond 1003) ; corps entier tête-pieds ; mises à jour (2922 o changent en 5 s). Disposition exacte ✗ (160×60 ou pavage 32×32 `?` : rendu 80×120 rayé/coupé). → **segmentation du joueur ✓** ; défaut en aval : classification des parties du corps / ajustement des articulations. Classification CPU (voir plus bas : orchestrateur `sub_9E716568`).
- `DASH_KINECT_DEPTH=raw4|mm8` (essais) : 0 squelette en complet (`rec5`), comme `raw` et mm.
- ✓ 4/12 tampons exécutés nativement (`ExecuteNuiCommandBuffer`) : petit (export profondeur + masque joueur format 61), intermédiaire (forêt : 3 arbres → feuilles 160×120 `1DC47000`/`1DC33000`/`1DC1F000`, probabilités des 31 parties 640×240 `1EB37000`), grand (VS `DF517706` ; PS `6C98` classification → `9253` centroïdes → `2361` → `7406` résidence/propositions → `F587` → `D185` niveau suivant, sommet 8×4). Copie 61 : pas/hauteur en blocs ×4 ; cible 8888 relue en bgra → rétablie ; `ForgetResolved` ; `PA_CL_CLIP_CNTL` bit 16 ; 2D empilée → 3D ; MRT non exportées masquées, tuiles EDRAM 1-3 suivies.
- ✓ CAUSE 1 : fetch 3D, `offsetX/Y/Z` ignorés par XenosRecomp → copies 18-57 nulles. Corrigé (0013).
- ✓ CAUSE 2 : VS `DF517706` teste les bits 0,4,8,12 du masque `1E960000` lu en entiers (`BodyPartBasePlayerMaskScale` = 0,5/1÷32/1÷512/1÷8192) sinon `v0`=NaN ; joueur écrit au bit 3 → classification en triangles ◢. Ordre écrit : R bit 0 … A bit 3 (`ExpandDXT3AAs1111(…, red_low)` pour les adresses marquées).
- ✓ CAUSE 3 : stencil de la forêt (base EDRAM `0x168`, pas 160, fonction ≠ 0) = couleur 8888 du dessin précédent, pré-permutée par le jeu (4 rectangles de 40 px, `u` décalé) car les tuiles de profondeur échangent leurs moitiés de 40 échantillons. Copie droite → feuilles hôte x 80-159 seulement, bandes dans `1EB37000`, côté gauche et bras sans proposition → `9E730EB0` (distance entre côtés > f1/5) et `9E7316C0` rejettent. Corrigé (`AliasColorToDepth`).
- ✓ Après : `[nui]` 1 suivi, état 2 (`rec4`, `rec5`, FIRSTUSE, lavapipe). Candidat : 31 meilleures positions par partie = tableau `[r6+4·r4]` de `9E731750` (vec4 : x, y px 320×240, z m ; une partie par 16 o).
- Oracle xenos (`--gpu_plugin=xenos`, plugin du runtime copié à côté de `dash`) : PM4 `0x5D` non implémenté (341 × « PRIMARY RINGBUFFER: Failed to execute packet ») → pas d'oracle du travail par image de dashnui ; trames non publiées.
- `rec4` (03/12, AppImage `be1f82b`, sans `reginfo.bin`, angle 6,5°) ; `rec5` (03/12, wt-squelette, `reginfo.bin`, angle 4,5°, 1800 img) : `work/kinect/`.
- ⚠ `rec2`/`rec3` inexploitables pour le suivi : plateau de table au bas du champ (profondeur invalide sous ligne ~320/~355), tête hors cadre (`color_0300`). Il faut un enregistrement corps entier.
- ✓ `ObOpenObjectByPointer` : handle valide pour `ObCreateObject` (`kernel_ob.cpp`). ✓ écran noir au boot = runtime `ExReleaseReadWriteLock` (écrivain jamais réveillé ; XAM `818BE5F0`, verrou `81C06354`), corrigé `6ae5586d` (10/10). Debug : `LD_PRELOAD` avec `prctl(PR_SET_PTRACER,ANY)`, mémoire invitée `/proc/<pid>/mem` à `100000000+addr`.
- Essai 29/11 : debout 2,5 m, 30 i/s sans perte, `work/kinect/rec3` (900 img). Hors dépôt : `rec2` (assis).

## Variables

`DASH_KINECT=0` (absent ; posé par suite banc), `DASH_KINECT_TRACE=1` (⚠ log gros), `DASH_KINECT_TILT=0|sim`, `DASH_KINECT_RECORD=d` (`_N`=90), `DASH_KINECT_REPLAY=d` (30 i/s sans matériel), `DASH_KINECT_FIRSTUSE=1`, `DASH_KINECT_FULLCAL=0|1`, `DASH_KINECT_DEPTH=raw`, `DASH_NGPU_NUIDUMP`, `DASH_NGPU_NUIREADBACK=0`.
`tools/kinect/` → `kinect_probe info|depth|color|tilt|led|accel|calib`.
⚠ tilt bas = depth 100 % invalide (`accel`, `tilt 0` avant enregistrement). SIGKILL laisse le flux actif (reg 06=2), sans danger.

## Voix « Xbox » : ✗ hors portée (jamais simulée)

| maillon | console | ici |
|---|---|---|
| matériel `02ad` (4 micros, FW rechargé à chaque mise sous tension) | | énuméré/ouvert seulement |
| FW `audios.bin` via Mca 8, fin 9 | XAM | vrai fichier DÉJÀ dans l'import : `SystemExtPartition/Content/0000000000000000/FFFE07DF/00008000/FFFE07DF00000001` (STFS : `audios.bin` 473 088 o, `fwversions.txt` 01.02.0708.00, `detroit.bin`, `NuiCam*.bin`, `pmc.bin`, `2bl.bin`) ; HLE monte le synthétique (anti-flash) → Mca 8 sans données |
| flux Mca 30 (AEC/beam, `XamVoiceGetMicArrayAudioEx`, `…SetMicArrayBeamAngle`) | | « succès sans données » ; dashnui appelle, reçoit rien |
| reconnaissance (dashnui + paquets langue) | | jamais alimentée ; emplacement des ressources ? |

Étapes : `historique/kinect.md`.

## Accès au capteur sans udev (AppImage)

Nœuds root 0664 → `LIBUSB_ERROR_ACCESS`. `tools/appimage/kinect_access.sh` (AppRun) : sysfs → si RW rien ; sinon question (kdialog/zenity/tty ; 120 s, 60 Gamescope) Autoriser/Pas maintenant/Ne plus demander ; 1 élévation/session : `pkexec` (127 si absent) → `sudo -A` → `sudo` ; veilleur root (script passé à `sh -c` : root ne lit pas le FUSE) pose `setfacl u:<uid>:rw` sur ces nœuds, resurveille 1 s (rebranchement ≤1 s ; host retente 2 s), s'arrête 30 s après dernier `dash|avatar|xdgame|AppRun`. ✗ chmod/chown/installation. Log `~/.local/share/xenondash/kinect-access.log`. Refus → démarre sans capteur, mémorisé session (`$XDG_RUNTIME_DIR/xenondash-kinect-refused`).
Brancher AVANT lancement. `XENONDASH_KINECT_ACCESS=auto|none|udev` | 1er mot de `~/.config/xenondash/kinect-access`. `--install-udev` (`60-xenondash-kinect.rules`, perdu aux MAJ SteamOS ?), `--uninstall-udev`, `--kinect-check`.
Tests `test_kinect_access.py` (`XENONDASH_KINECT_{SYSFS,DEVFS,ELEVATE,ANSWER,UDEV_DIR}`).
Non vérifié matériel : vraie ACL, pkexec Deck, Mode Jeu (✗ agent polkit), compte `deck` sans mdp.

## Reste

Capteur réel avec joueur suivi : geste → Guide Kinect (`XNotifyBroadcast(6001A)`), silhouette, capture FIRSTUSE noire ; émetteur msg `41` (Hub) ; navigation main ; audio ; Deck sans udev ; Kinect Adventures.
Mesures NUI/Hub 29/11 : `historique/kinect.md`.
