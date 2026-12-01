# Archive : kinect.md (récit et correctifs datés)

> Archive, ne pas lire sauf besoin. L'état courant est dans `docs/kinect.md`.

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

