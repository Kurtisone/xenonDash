# Capteur Kinect natif (Dashboard Kinect 2.0.13604)

Chantier lancé le 2026-11-28 avec un Kinect 1414 réel (caméra `045e:02ae`, moteur `02b0`, audio `02ad`). Notes détaillées des agents (non versionnées) :
`work/notes/kinect_pscam.md` (interface noyau vue par XAM), `dashnui.md` (runtime NUI), `kernel_kinect.md`, `dashnui_recomp.md`, `nui_gpu.md`, `nui_calib.md`, `nui_skel.md`.

## Architecture

Sur la console, le pilote de la caméra est dans le **noyau** ; XAM ne fait que **gérer** le capteur (présence, version, firmware, calibration, moteur, LED, ventilateur)
et le moteur NUI du Dashboard est **`dashnui.xex`** (flux, plan du sol, suivi du squelette sur GPU, voix, identité), chargé par `dash.xex`. `dash.nuihub.xex` (Kinect Hub),
`dash.NuiFirstUse.xex` (premier usage) et `nuihud.xex` s'appuient dessus. Ici :

| Couche | Fichier | Rôle |
|---|---|---|
| Pilote hôte | `common/src/kinect/kinect_host.{h,cpp}` | libusb : commandes PS1080, registres, profondeur 11 bits et Bayer 640x480 à 30 i/s, moteur, LED, accéléromètre, hotplug |
| HLE noyau | `common/src/kernel_kinect.cpp` | `UsbdGetNatal*`, `UsbdNatalHubRegisterNotificationCallback`, `PsCamDeviceRequest`, `DetroitDeviceRequest`, `McaDeviceRequest` |
| Imports de dashnui | `common/src/kernel_nui_imports.cpp`, `src_xui/dashnui_*_imports.cpp` | imports noyau/XAM manquants ; 100 ordinaux D3D de `dash.xex` |
| Module | `[[modules]]` dashnui de `dash_manifest.toml` | base `0x9E490000`, table `0x85000000` ; fichier `assets/sep/dashnui.xex` (non versionné) |
| Rendu | `native_gpu/src/front_profile.cpp`, `ngpu_core/src/renderer.cpp` | front D3D propre à dashnui, 41 shaders traduits (patch XenosRecomp 0011), Resolve relus en mémoire invitée |

Sécurité : **aucune écriture de flash, de firmware ni de paramètre persistant** n'atteint le capteur (PsCam code 19 opcodes 13/14/15/17 simulés, flash vide en mémoire,
paquet `NATALDEVICEPACKAGE` synthétique, versions déclarées à jour). Seuls passent au matériel : registres de flux, lecture des paramètres fixes, état et accéléromètre,
inclinaison (bornée à ±27°), LED.

## Faits établis

- XAM : machine d'état `sub_819DAAE8` (état `0x81C2B2A4`), prête à l'état 12 (~5,5 s) ; `XamNuiIsDeviceReady` = bit 1 de `0x81C2B2AC`. L'état 1 attend la chaîne de mise à jour
  (drapeau `0x81BFD1A0`, posé par le HLE : le Dashboard est lancé sans elle). Rappels d'arrivée appelés juste après leur enregistrement.
- PsCam : bloc dont le 1er mot est le code ; 0x103 = asynchrone (rappel `cb(bloc, statut)` en invité). Code 0 : état (8 pour XAM, 2 pour dashnui une fois démarré : 4 lui fait
  abandonner le traitement). Code 5 : 2 jeux de 4 tampons physiques (profondeur `0x96000` mots 16 bits BE, couleur Bayer `0x4B000`). Code 11 : table de calibration servie
  depuis les paramètres fixes réels (PS1080 opcode 0x04, lecture seule).
- Detroit `0xF0410` : accéléromètre x,y,z (int16 BE en +8/+14/+20) ; `XamNuiCameraElevationGetAngle` = atan2(az, ay). L'auto-inclinaison de dashnui demande -25° tant que le sol est
  inconnu, puis 0°.
- `dash.xex` charge dashnui par `XdfLoadXexFromCache` quand `XamPackageManagerGetExperienceMode() & 2` ; NUIPACK (`FFFE07DF00000008`, `database.gmsodf`, `hands.gmsodf`)
  trouvé et monté par XAM recompilé ; `LDIDecompress` garde un décodeur LZX par poignée (`xam_kernel_stubs.cpp`).
- Contexte du Dashboard (`XamGet/SetDashContext`) tenu par XAM (`0x81BFE098`). Menu principal d'une console configurée : NUI léger (drapeaux `0x40000332`) ; le suivi complet
  (`0x4000011B`) est celui du premier usage Kinect (contexte 3).

## Variables

`DASH_KINECT=0` (capteur absent, comportement d'avant ; posé par la suite du banc), `DASH_KINECT_TRACE=1` (chaque requête), `DASH_KINECT_TILT=0|sim` (inclinaison journalisée
seulement, ou simulée), `DASH_KINECT_RECORD=<dossier>` (+ `DASH_KINECT_RECORD_N`, 90 images par défaut) et `DASH_KINECT_REPLAY=<dossier>` (rejeu à 30 i/s sans matériel),
`DASH_KINECT_FIRSTUSE=1` (chemin du premier usage), `DASH_KINECT_DEPTH=raw`, `DASH_NGPU_NUIDUMP` / `DASH_NGPU_NUIREADBACK=0` (Resolve de dashnui).
Outil : `tools/kinect/kinect_probe` (`info`, `depth`, `color`, `tilt`, `led`, `accel`, `calib`). Enregistrements de référence hors dépôt : `work/kinect/rec2` (personne assise).

## Commande vocale « Xbox » : état (2026-12-01)

**Hors de portée pour l'instant : dire « Xbox » ne peut rien déclencher.** Aucune donnée audio n'atteint XAM ni `dashnui`, et la reconnaissance
ne sera jamais simulée (pas de mot-clé détecté par l'hôte ni d'événement fabriqué). Ce qui existe et ce qui manque, maillon par maillon :

| Maillon | Sur la console | Ici |
|---|---|---|
| Matériel | `045e:02ad` (réseau de 4 micros) : sans firmware en RAM, il ne produit rien ; le firmware est rechargé à **chaque** mise sous tension | énuméré et ouvert par `kinect_host` (« audio présent (ouvert) »), rien d'autre |
| Firmware audio | `audios.bin` du paquet `NATALDEVICEPACKAGE` (`FFFE07DF00000001` de la partition système étendue), envoyé par XAM en morceaux (Mca code 8), fin par le code 9 | **le vrai fichier est déjà dans l'import de l'utilisateur** : `SystemExtPartition/Content/0000000000000000/FFFE07DF/00008000/FFFE07DF00000001` (STFS : `audios.bin` 473 088 octets, `fwversions.txt` 01.02.0708.00, `detroit.bin`, `NuiCam*.bin`, `pmc.bin`, `2bl.bin` ; lu par `tools/stfs.py`) ; le HLE monte pourtant un paquet **synthétique** (versions 0, `audios.bin` vide) pour qu'aucune mise à jour de flash n'atteigne le capteur : XAM n'envoie donc aucun octet (Mca 8 jamais appelé avec des données) |
| Flux audio | Mca code 30 : lecture des échantillons du réseau de micros (avec annulation d'écho / formation de faisceau, `XamVoiceGetMicArrayAudioEx`, `XamVoiceSetMicArrayBeamAngle`) | `McaDeviceRequest` code 30 rend « succès sans données » ; `XamVoiceGetMicArrayAudioEx` est appelé par `dashnui` (journal : « appel 1 par XAM recompilé ») et ne reçoit rien |
| Reconnaissance | moteur de parole de la NUI (`dashnui.xex` : « voix » ; modèles acoustiques et grammaires dans les paquets de langue du système) | code recompilé présent, jamais alimenté ; emplacement exact des ressources de reconnaissance **non établi** (à chercher : imports et chaînes de `dashnui`, paquets `FFFE07DF*` de langue) |

Ce qu'il faudrait, dans l'ordre (chaque étape mesurable sur le capteur réel, aucune n'est faisable sans lui) :
1. **Envoi du firmware audio au matériel** par le chemin de la console : monter, pour le seul `audios.bin`, le fichier réel du paquet `FFFE07DF00000001` (les autres
   fichiers et les versions restent synthétiques : aucune écriture de flash caméra/moteur), laisser XAM le découper (Mca 8/9) et transmettre ces morceaux au
   chargeur d'amorçage USB du `02ad` (protocole documenté par libfreenect, `audios.bin` étant le fichier que son `fwfetcher` extrait de cette même mise à jour) ;
   vérifier la ré-énumération du périphérique et la réponse des codes Mca 0/2/26 (état et versions réels au lieu des constantes actuelles).
2. **Capture isochrone** des 4 canaux (libusb, transferts iso du `02ad` une fois démarré), file circulaire cadencée, puis réponse du Mca code 30 au format
   attendu par XAM (taille de bloc, fréquence, entrelacement, horodatage : à établir par décompilation de l'appelant du code 30 dans XAM, `tools/ghidra/xd_ghidra.py`).
3. **Ressources de reconnaissance** : identifier ce que `dashnui` ouvre pour la parole (journal `DASH_TRACE_XEXLOAD=1`, `XamContentOpenFile`, VFS) et
   l'importer de la mise à jour officielle si ce n'est pas déjà fait.
4. Seulement alors : dire « Xbox » devant le capteur et observer les notifications NUI de `dashnui` (sans aucun raccourci côté hôte).
Le capteur étant débranché sur le poste de développement, ces étapes restent à faire avec le matériel ; elles n'ont pas été commencées pour ne rien livrer
sans mesure (une transmission de firmware non vérifiée à un périphérique réel est exclue).

## Accès au capteur sans règle udev (AppImage, 2026-12-01)

Les nœuds `/dev/bus/usb/BBB/DDD` du capteur (`045e:02ad` audio, `02ae` caméra, `02b0` moteur) appartiennent à root (0664) : libusb ne peut pas les ouvrir
en écriture (`LIBUSB_ERROR_ACCESS`, message de `kinect_host.cpp` avec le nœud et les deux remèdes). Sur SteamOS, `/etc` et `/usr` ne survivent pas
(toujours) aux mises à jour : la règle udev reste **facultative**. Mécanisme par défaut, `tools/appimage/kinect_access.sh` appelé par l'AppRun avant le Dashboard :
1. nœuds du capteur trouvés par sysfs (`/sys/bus/usb/devices/*/idVendor`, `idProduct`, `busnum`, `devnum`) ; s'ils sont lisibles et écrivables : rien à faire ;
2. sinon, une question (kdialog, zenity, ou terminal ; bornée à 120 s, 60 s sous Gamescope) : « Autoriser » / « Pas maintenant » / « Ne plus demander » ;
3. « Autoriser » : **une** élévation par session, `pkexec` (agent polkit de KDE en Mode Bureau ; si absent, code 127) puis `sudo -A` avec une fenêtre de mot de passe,
   puis `sudo` en terminal. Elle lance un **veilleur root** (le script se passe lui-même en argument à `sh -c` : root ne peut pas lire le montage FUSE de l'AppImage)
   qui pose `setfacl -m u:<uid>:rw` sur ces seuls nœuds et les resurveille chaque seconde : un capteur rebranché (nouveau numéro de périphérique) reçoit l'ACL
   en ≤ 1 s, et `kinect_host` retente l'ouverture toutes les 2 s. Le veilleur s'arrête 30 s après le dernier processus XenonDash de l'utilisateur
   (`dash`, `avatar`, `xdgame`, `AppRun` : le superviseur relance l'AppImage entre Dashboard et jeu). Rien n'est installé : l'ACL disparaît au débranchement
   ou au redémarrage. Ni `chmod` ni `chown`. Journal : `~/.local/share/xenondash/kinect-access.log`.
4. sans accès (refus, pas d'élévation possible, pas de fenêtre) : message clair (console + notification) et le Dashboard démarre **sans capteur** ; un refus n'est
   plus redemandé pendant la session pour les mêmes nœuds (`$XDG_RUNTIME_DIR/xenondash-kinect-refused`).
Le capteur doit être branché **avant** le lancement (le HLE ne déclare le capteur utilisable qu'au démarrage) ; un rebranchement en cours de session est suivi.
Réglages : `XENONDASH_KINECT_ACCESS=auto` (défaut) | `none` (ne rien faire) | `udev` (règle attendue, aucune élévation) ; à défaut, premier mot de
`~/.config/xenondash/kinect-access` (écrit `none` par « Ne plus demander »). Règle permanente pour qui la veut : `XenonDash-Kinect.AppImage --install-udev`
(copie `60-xenondash-kinect.rules` dans `/etc/udev/rules.d`, `udevadm control --reload`, `udevadm trigger`), `--uninstall-udev` ; à refaire si une mise à jour
de SteamOS l'efface. Diagnostic : `--kinect-check` (nœuds, droits, mode, veilleur). Tests sans matériel : `python3 -m unittest tools/tests/test_kinect_access.py`
(faux sysfs et `/dev/bus/usb` par `XENONDASH_KINECT_SYSFS` / `XENONDASH_KINECT_DEVFS`, élévation simulée par `XENONDASH_KINECT_ELEVATE`, réponse imposée
`XENONDASH_KINECT_ANSWER`, rebranchement, fin de session, modes, règle udev dans un dossier de test `XENONDASH_KINECT_UDEV_DIR`).
**Non vérifié sur matériel** (capteur débranché le 1er/12) : vraie ACL sur un vrai nœud, `pkexec` sous KDE du Deck, comportement en Mode Jeu (Gamescope : pas d'agent
polkit, fenêtres peut-être invisibles ; d'où la borne de temps), compte `deck` sans mot de passe (à créer avec `passwd` pour pouvoir élever).

## Pièges

- Un capteur incliné vers le bas (auto-inclinaison) regarde le bureau : profondeur 100 % invalide. Vérifier `kinect_probe accel` et remettre `tilt 0` avant d'enregistrer.
- Un arrêt par SIGKILL laisse le flux actif (registre 0x06 = 2) : sans danger, le démarrage suivant le reconfigure.
- Le `dash.log` d'un essai avec capteur grossit vite (`DASH_KINECT_TRACE`).

## Essai avec une personne (2026-11-29)

Utilisateur debout à ~2,5 m, main levée 30 s, menu principal par défaut : capteur prêt en 5,5 s, 30 i/s sans perte, enregistrement `work/kinect/rec3`
(900 images). Le Dashboard affiche en bas à droite le **cadre de la vue Kinect** (bordure blanche) mais son contenu reste **noir** (sur console : silhouette du joueur) ;
le geste n'ouvre rien (Kinect Hub non recompilé).

Cadre noir, cause établie (statique) : la boucle NUI de `dash.xex` (`sub_92171C88` → `sub_921774C8`) ne demande les images que si
`NuiSkeletonGetNextFrame` réussit, donc seulement avec le suivi complet (`0x4000011B`). Au menu principal d'une console configurée, `sub_92171EE8`
ne le choisit que si `[0x929694A0]` (lecture I2C par le SMC, commande `0x11`, périphérique `0x90`, registre 3, `sub_92177A40`, tentée seulement si
`XboxHardwareInfo.Flags & 0xF0000000`, type de carte mère) **et** `XboxHardwareInfo.Flags & 0x1000` (matériel « Argon » : XAM appelle
`HalGetNotedArgonErrors` sous ce bit) ; sinon (console « Fat », la référence de l'utilisateur) NUI léger `0x40000332`, chemin normal.
`[0x92969498]` = configuration Kinect à faire (OOBE « Kinect Sensor », `DASH_KINECT_FIRSTUSE=1`).
**Mesuré en NUI léger** (mémoire invitée lue par `/proc`) : `NuiSkeletonTrackingEnable(…, 2)` est appelé par `sub_92177218` dans les deux modes et
accepté par dashnui (`0x40000332 & 0x208`) : suivi `[0x9E7F5F6C]` = 1, capteur `[0x9E7F5700]` = 1, ~30 images/s traitées (`0x9E7F823C`). Mais
l'événement « trame de squelette prête » (`0x9E7F5F70`) n'est jamais signalé : `NuiSkeletonGetNextFrame` (`0x9E6A4AE0`) expire (`0x8000000A`),
`dash.xex` ne demande donc pas les images et la texture du cadre (`0x929BD2AC`) reste nulle. Le cadre noir, le geste de la main et le Kinect Hub
ont la même cause : la chaîne de suivi par image de dashnui (`sub_9E6B1EA0`, publication par `sub_9E6A4478`/`sub_9E6A4510`) ne produit aucune
trame, en mode léger comme complet.
**Corrigé (2026-11-29)** : dashnui enchaîne sa chaîne de suivi par `D3DDevice::InsertCallback` (`0x921989F0`, deux rappels par image : `9E6B0F80`
différé, `9E6AC2F8` immédiat), que le GPU nul n'exécutait jamais. Relais natif (`null_gpu.cpp`, fil `native-gpu-callbacks`, ordre d'insertion ;
`DASH_NGPU_GPUCALLBACKS=0` le coupe) : trame signalée, images demandées par `dash.xex` (30/s), ~28 messages `0x2B002`/s à XAM en rejeu `rec3`.
Le cadre reste noir : son tampon (pool 1, type 5, `0xBD1E0000`, 320x240) n'est jamais écrit (rédacteur de la silhouette non identifié ;
l'oracle xenos est noir aussi). `DASH_KINECT_FIRSTUSE=1` avec le relais : SIGSEGV dans `CompleteRequest` (`kernel_kinect.cpp`), à examiner. `ObOpenObjectByPointer` rend désormais un handle valide
pour les objets de `ObCreateObject` (flux d'images de dashnui, `kernel_ob.cpp`).

Écran noir au démarrage avec capteur (1 essai réel sur 2, 3 rejeux sur 5) : **défaut du runtime** `ExReleaseReadWriteLock` (écrivain en attente jamais
réveillé après un détenteur exclusif), fil de démarrage de XAM bloqué dans `sub_818BE5F0` (verrou `0x81C06354` du gestionnaire de paquets). Corrigé
dans le runtime (`a5b04cc3`) : 10 démarrages sur 10. Diagnostic : `LD_PRELOAD` d'une bibliothèque qui appelle `prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY)`
pour attacher gdb à un `dash` bloqué (`ptrace_scope` = 1 ; sous gdb lancé par `--gdb`, la course ne se produit plus), puis lecture de la mémoire
invitée par `/proc/<pid>/mem` à `0x100000000 + adresse`.

## Kinect Hub et gestes (mesuré le 2026-11-29, notes `work/notes/nui_hub.md`)

- Message `0x41` = charge `dash.nuihub.xex`, `0x42` = `dash.natalpregame.xex` (chaînes lues en mémoire ; inversés dans les notes plus anciennes).
  La chaîne `sub_9216B190` ← `sub_9216B740` ← `sub_92174AA8` ne part qu'à l'initialisation de `dash.xex` (données de lancement `[0x929694C8]`) :
  aucun geste en cours d'exécution ne poste `0x41` ; l'émetteur reste à trouver.
- Côté XAM : `0x2B002` → `XamNuiHudInterpretFrame` → moteur d'engagement du HUD → `XNotifyBroadcast(0x6001A)` → `XamShowNuiGuideUI` (Guide Kinect).
- Rejeu `rec3` : les 6 squelettes restent à l'état 0 (personne suivie) ; sujet trop près (tête hors champ, jambes coupées, sol invisible).
  Enregistrement à refaire (`rec4`) : capteur à 0°, 2,5 à 3 m, corps entier dans l'image, pièce dégagée ; 5 s immobile, main droite levée
  au-dessus de l'épaule 5 s puis petit signe 3 s, main baissée 3 s, puis (hypothèse, geste du Guide Kinect) main gauche sur la hanche et bras
  droit écarté à ~45° vers le bas 3 s ; 30 s (`DASH_KINECT_RECORD_N=900`).
- Corrigé : `ObDereferenceObject` sur les corps de `ObCreateObject` (pools d'images de dashnui) ne passe plus au runtime, qui détruisait leur
  événement et libérait son handle (repris par un fichier : SIGSEGV en premier usage).

## Modules NUI recompilés (2026-11-29, notes `work/notes/nui_modules.md`)

- `nuihud.xex` (Guide Kinect, 317 fonctions, base `0x90100000`, groupe de génération propre, table `0x85500000`) : chargé par XAM sur
  `XamShowNuiGuideUI` (message `0x21030`, `sub_8189BE20`) ; XAM décharge le XUI de même base avant (jamais deux à la fois). Affiche « Kinect Guide ».
- `dash.nuihub.xex` (Kinect Hub, 783 fonctions, base `0x9CE80000`, table `0x85400000`) : chargé par `dash.xex` (`0x41`, `XdfLoadXexFromCache`) ;
  132 imports par ordinal de `dash.xex` et 5 de dashnui (`src_xui/dash_nuihub_dash_imports.cpp`, `tools/gen_nui_dash_imports.py`). Affiche
  « Kinect Hub » (Open Tray, Kinect Tuner, Sign In). `XexGetModuleHandle(-1)` (module courant), non géré par le runtime, est servi par l'exécutable.
- Déclencheurs de diagnostic (désactivés par défaut) : `DASH_TEST_NUIHUB=<s>` ou `=boot` ; Guide Kinect : `DASH_XAM_REDIRECT=XamShowNuiGuideUI
  DASH_TEST_UI=25 DASH_TEST_UI_CALL="XamShowNuiGuideUI:0,0"` ; `DASH_NUI_IMPORT_STATS=1`. Aucun shader dans ces deux modules.

- Kinect Tuner : le Hub appelle `XamShowNuiTroubleshooterUI(255, 0, 0x200000)` ; XAM charge alors `\sep\20352400\Guide.NuiTroubleshooter.xex`
  (XUI de XAM, 1937 fonctions, base `0x90100000`, groupe de génération propre, table `0x85600000`), recompilé : menu Tracking / Audio / Calibration,
  pages Sensor Position, Sensor Angle, Body Tracking. Le mode `0x200000` (appel du Hub) n'est qu'une vérification matérielle sans interface quand le
  capteur est sain ; l'interface : `DASH_XAM_REDIRECT=XamShowNuiTroubleshooterUI DASH_TEST_UI=25 DASH_TEST_UI_CALL="XamShowNuiTroubleshooterUI:255,0,0x800000"`.
  Depuis le 1er/12 (soir), `XamShowNuiTroubleshooterUI` de `dash.xex` (System Settings > Kinect Settings > Kinect Tuner, mode `0x840000`)
  est redirigé par défaut vers XAM : le Tuner s'ouvre aussi depuis les réglages (il partait au HLE du runtime, qui ne fait rien).
  Sa vue caméra (panneau droit, « Hand tracking ») reste vide : le tampon type 5 (320x240, 16 bits) passé par la trame `0x2B002` (+0xAC4) n'est jamais écrit par dashnui,
  même cause que le cadre Kinect noir du Dashboard (auteur de l'écriture non identifié).
- Vue Kinect (cadre noir, notes `work/notes/nui_view2.md`) : en mode léger dashnui ne dessine ni ne résout rien après l'init ; en mode complet
  son moteur tourne sans dessin. Le chemin GPU de `sub_9E70C830` dépend du périphérique `[0x9E7F5698]` (structure de configuration `0x9E7F5680` :
  4, nombre, 480, 640…), nul dans l'image, écrit par aucun code de dashnui, ni passé par `dash.xex` (`NuipInitialize(drapeaux, 1, 0x92003AA0 ×3)`,
  `sub_92177218`), ni importé (aucun import de variable) : très probablement nul aussi sur la console (chemin optionnel). **Hypothèse retenue** : la
  vue ne montre que les silhouettes des joueurs suivis, noire sans personne (rec3) ; à vérifier avec `rec4`. 9 conteneurs de shaders `0x102A0E0x` (tools/hud_shaders.py). La manette ne déplace pas la sélection dans le Hub (hypothèse : piloté par la main NUI).
- Bandeau noir en haut du Hub et de l'OOBE corrigé dans `ngpu_core` (`TrackEdram` : écriture de profondeur seulement avec `Z_ENABLE`).

Journal `[nui] trame de squelettes` (toujours actif, 1er/12) : états de suivi des 6 squelettes de la trame que `dash.xex` passe à
`XamNuiSkeletonScoreUpdate` (`sub_9216F930`), à la première trame, à chaque changement du nombre de suivis et toutes les 60 s.
Avec le capteur réel et une personne devant, il tranche l'hypothèse « vue noire faute de joueur suivi ».

## Reste

Enregistrement `rec4` avec une personne suivie (protocole plus haut) : vérifier que les squelettes passent à l'état 2, que le geste ouvre le Guide
Kinect (`XNotifyBroadcast(0x6001A)`) et que la vue Kinect montre la silhouette ; émetteur du message `0x41` (Kinect Hub) en cours d'exécution ;
navigation à la main dans le Hub ; audio (firmware `audios.bin`, Mca code 30, voix) ; AppImage avec capteur sur une autre machine (accès sans udev à valider sur le Deck) ;
recompilation générique avec Kinect Adventures.
