# Plan : les Dashboards Xbox 360 en natif Linux

## Objectif

Une version par interface, la plus récente de chaque génération : **Blades** (2.0.6770), **Kinect** (2.0.13604) et **Metro** (2.0.17559), recompilées en natif (rendu D3D natif, XAM recompilé quand un `xam.xex` complet existe),
livrées en AppImage et capables de **lancer des jeux** recompilés à la demande. Les fichiers Microsoft ne sont jamais versionnés : l'AppImage les importe d'une mise à jour officielle fournie par l'utilisateur.
**Front actuel : le Kinect 13604** (HUD, profil, Guide, avatar, jeux). Blades et Metro sont reportés à la demande de l'utilisateur. Reprise du travail : [docs/REPRISE.md](docs/REPRISE.md).

## Décisions

| Sujet | Décision |
|---|---|
| Runtime | **ReXGlue dérivé, intégré au dépôt** (`runtime/`, ex-dépôt `xenondash-sdk` fusionné avec son historique le 2026-12-01) : noyau HLE, audio, entrées, codegen. Construit automatiquement quand ses sources changent (`tools/runtime.py`). Le remplacer reviendrait à réécrire Xenia |
| XAM | **Recompilé** (module ReXGlue) quand un `xam.xex` complet et déchiffrable de la même version existe ; sinon HLE. Blades 6770 : base 1888 indéchiffrable, HLE |
| Versions | Une par interface ; 6717, 7258, 5759, 4532, 2255 restent en l'état |
| Zéro émulation | GPU par rendu natif D3D (`ngpu_core`, shaders traduits hors ligne) ; jeux recompilés seulement, un jeu sans rendu natif est refusé ; Xenia et le plugin `xenos` ne servent que d'oracle de comparaison |
| Licence | **GPL-3.0** (reprise du code de Skate1Native) |
| Lecteur optique | simulation de disque supprimée (2026-11-21) : lecteur vide et muet ; les jeux passent par le dossier de jeux |
| Distribution | binaires recompilés = traduction de code Microsoft : usage personnel, jamais publiés |

## Phases

- **P0 Restructuration multi-versions (fait)** : `common/` partagé, `dashboards/<version>/`, runtime ReXGlue dérivé (dépôt unique depuis le 2026-12-01). [docs/technique.md](docs/technique.md).
- **P1 Contenu, Stored Game Items (fait)** : sauvegardes et téléchargements en paquets STFS par profil, énumération, métadonnées, suppression, copie, import (`tools/content_import.py`). Reste : voir To-Do.
- **P2 Chaîne de portage (fait)** : `tools/port_dashboard.sh` (extraction, assets, codegen en boucle, build, smoke) ; 6770 régénéré à l'identique.
- **P3 Versions Blades (en partie, reporté)** : 6717 OK ; 7258 partiel ; 5759 et 4532 écran noir ; 2255 impossible (deltas sans base). Tableau : [docs/technique.md](docs/technique.md).
- **P4 XAM recompilé (Kinect fait en grande partie)** : 17559 en HLE affiché, prototype de XAM recompilé ; 13604 : XAM, HUD et 8 modules XUI recompilés, redirection des imports, entrées, profil, Guide, avatar ([docs/xam_recompile.md](docs/xam_recompile.md)). Reste : voir To-Do. Metro reporté.
- **P5 Lancement des jeux (fait)** : registre `games.toml`, hooks `XamLoaderLaunchTitle*`, superviseur détaché qui relance le Dashboard au retour ; My Games, Play Game ([docs/technique.md](docs/technique.md), [docs/jeux.md](docs/jeux.md)).
- **P6 AppImage (fait)** : `XenonDash-Kinect.AppImage` (rendu natif, import au premier lancement, shaders générés, chaîne de recompilation embarquée). Reste : voir To-Do (tests sur le Deck).
  1er/12 : accès au capteur Kinect sans règle udev (ACL temporaire, [docs/kinect.md](docs/kinect.md)), portabilité SteamOS 3.9 stable (glibc 2.43, libstdc++ 16.1 : versions
  glibc abaissées, libstdc++ de compatibilité), recompilation de jeux contre un sysroot embarqué (SteamOS sans en-têtes), mode titre depuis l'AppImage
  ([docs/technique.md](docs/technique.md), « Steam Deck ») ; Kinect Adventures! construit depuis l'AppImage extraite sans en-têtes système.
- **P7 Rendu natif D3D (fait pour le Kinect)** : noyau `ngpu_core`, façades 6770, 13604 et HUD de XAM, parité mesurée contre l'oracle `xenos` ([docs/ngpu_core.md](docs/ngpu_core.md)). Reste : voir To-Do (32:9 reporté).
- **P8 Fusion des ports, recompilation à la demande (fait en grande partie)** : runtime et XenosRecomp unifiés, noyau commun, recettes (`games/<TitleID>/`, `tools/recipe_build.py`), bibliothèque de jeux, recompilateur générique
  ([docs/jeux.md](docs/jeux.md)). Skate de bout en bout depuis la Game Library (12 à 25 min à froid) ; Skate en mode générique atteint son écran-titre. Les fenêtres ImGui sont retirées : le rendu est natif, aucune fenêtre ImGui ;
  la progression de construction passe par une boîte de message de XAM (palier N5). Reste : voir To-Do.

## Risques connus

- Lavapipe (rendu logiciel sous Xvfb) se fige sur certaines transitions : les points que le banc ne vérifie pas se testent sur le Deck.
- Exceptions C++ du Dashboard fatales (`RtlUnwind` absent du runtime) ; stubs du runtime qui renvoient leur 1er argument ou n'écrivent pas leurs sorties : à auditer ([docs/REPRISE.md](docs/REPRISE.md), « Pièges »).
- Temps, disque et mémoire de la recompilation d'un jeu ; chaîne de compilation chez l'utilisateur.

## To-Do (Kinect 13604)
Par ordre de priorité. Ce que le banc ne peut pas vérifier se teste sur le Deck. **Validé sur le Deck le 2026-11-27** : lancement et texte, manette du Deck et Afterglow
(Guide, clavier virtuel, bouton Guide de chaque manette, rebranchement), bibliothèques depuis le Guide, Clock, question de résolution, sous-menu Profile, connexion, création de profil.
0. **Deck : freeze après la connexion au profil** (1er/12 au soir) : **corrigé** (connexion par My Xbox > Sign In > profil : `XamIsUIActive`
   valait 1 en permanence, `dash.xex` attendait sans fin la fermeture de signin ; désormais export de XAM, voir REPRISE). Kinect Tuner des
   réglages du Dashboard redirigé vers XAM (s'ouvre). À vérifier sur le Deck avec la nouvelle AppImage ; cadre noir de la vue Kinect : lire les
   lignes `[nui] trame de squelettes` du journal (personne suivie ou non) avant toute autre hypothèse.
   Ancien point « cadre noir » après la sélection du profil : non reproduit au banc RADV + Wayland (connexion, My Xbox, avatar, rejeu Kinect affichés) ; blocage
   FIFO de Wayland corrigé (attente bornée, repli MAILBOX). Attendre le fichier `--diag` du Deck (lignes `[ngpu]` : surface, swapchain, part de pixels non noirs)
   avant toute autre hypothèse ; vérifier si le « cadre » est la vue Kinect (noire sans joueur suivi). Détail : [docs/REPRISE.md](docs/REPRISE.md).
1. **Avatar (priorité)** — 2026-11-28 : Customize Avatar ouvre le **vrai éditeur** `AvatarEditor.xex` recompilé (second exécutable `avatar`, aller-retour par le superviseur, AppImage `f19d6c5a…`) ;
   au banc : Change My Features, My Style, changement d'habit, Save and Exit, avatar modifié dans My Xbox et conservé après relance. **À vérifier sur le Deck** (journal `avatar.log` à côté de `dash.log`).
   Corrigés le 28/11 : icônes des grilles (Resolve recadré, [docs/ngpu_core.md](docs/ngpu_core.md)), 2 pixel shaders à constante de boucle `i16` (91/91), retour sur My Xbox
   (commande de retour `0x35`), paramètres système persistants (`xconfig.toml`, langue appliquée). Reste : Marketplace (hors ligne) ; branches non résolues `0x920E7EC0`/`0x92231D1C` ;
   Family Settings (code d'accès) non vérifié au banc ;
   au banc, un profil connecté par la seule manette 2 n'apparaît pas dans le hub alors que le Guide le montre connecté.
2. **Toast « signed out »** absent (banc et Deck). Mesuré le 2026-11-27 (`DASH_LOGON_TRACE=1`) : la déconnexion par le Guide (X, Yes) vient de `hud.xex` (`XamUserLogon`, lr `0x913F9D80`,
   drapeaux `0x28`, `0x29` dans la tâche) ; l'étape « application » de XAM (`sub_818B0200`) ne met en file les toasts signed out/in (`XNotifyQueueUI` 6, 7/9, 8) que si le bit `0x20` est NUL :
   cette déconnexion ne passe donc jamais par là, ni sur console. La connexion par signin (`0x425`) non plus. Reste à trouver d'où venait le toast observé au banc avec `f97da85`
   (autre chemin de déconnexion, par le hub, `XamUserLogon` de `dash.xex` ?) : ne pas chercher dans les notifications XN_.
3. **Interface Xbox** : relier le bouton « Achievements » du hub (`dash_guide_actions.cpp`) ; texte d'une boîte ouverte figé (`XuiTextElementSetText`) ; progression d'une vraie construction ;
   `XamIsUIActive` encore au HLE (relances de la boîte de résolution) ; autres imports d'interface en stubs du runtime, non appelés hors ligne.
4. **Profil** : `XamUserReadProfileSettings(Ex)` et `Write` vers XAM (lecture par XAM : image du joueur absente ; voir [docs/xam_recompile.md](docs/xam_recompile.md)).
5. **Succès** débloqués par un titre (aucun profil de test n'en a), notifications `XN_` de déblocage.
6. **Résolutions et format d'image** : le mode choisi est annoncé mais le rendu reste en 1280x720 ; étirement 32:9 (reporté).
7. **Bibliothèques média** : lecture d'un média ; sources Computer, Portable Device et Current Disc.
8. **Lecteur optique réel** exposé en `\Device\CdRom0` (sans vrai lecteur : vide et muet).
9. **Jeux** : XDK tardives (Trials Fusion : image noire) ; Crackdown refusé par le mode générique (Resolve 0,83, Swap 0,75 < 0,85 : recette dédiée) ; ISO et GOD réels.
10. **Kinect** (chantier lancé le 2026-11-28, capteur 1414 branché sur la machine de développement : `045e:02ae` caméra, `02b0` moteur, `02ad` audio ; règle udev
   `tools/kinect/60-xenondash-kinect.rules`). Fait : pilote hôte libusb (`common/src/kinect/`), HLE noyau `Usbd*Natal*`/`PsCam`/`Detroit`/`Mca` (`kernel_kinect.cpp` :
   XAM voit le capteur prêt, flash et firmware simulés, jamais écrits), `dashnui.xex` (runtime NUI du Dashboard) recompilé et alimenté à 30 i/s, son travail GPU en rendu
   natif (41 shaders, Resolve relus), calibration et moteur réels, enregistrement/rejeu (`DASH_KINECT_RECORD`/`REPLAY`). Menu principal en NUI léger (`0x40000332`, comme
   sur console). Fait aussi (29/11) : verrou RW du SDK (interblocage au démarrage), rappels D3D `InsertCallback` relayés (trames `0x2B002` publiées),
   plus de plantage en premier usage (`ObDereferenceObject` des objets de `ObCreateObject`), Guide Kinect (`nuihud.xex`), Kinect Hub (`dash.nuihub.xex`) et
   Kinect Tuner (`Guide.NuiTroubleshooter.xex`) recompilés et affichés (déclencheurs de diagnostic), bandeau noir du rendu natif corrigé. Reste : enregistrement
   `rec4` avec une personne suivie (geste → Guide/Hub, silhouette dans la vue Kinect, aujourd'hui noire faute de joueur suivi ; protocole dans kinect.md) ;
   recompilation générique avec Kinect Adventures (`~/XenonDash/Games`) ; audio des micros et voix (hors de portée pour l'instant : aucun flux audio, firmware `audios.bin` réel non transmis ; étapes dans kinect.md) ; AppImage à tester avec le capteur (accès sans udev par ACL temporaire,
   1er/12 : à valider sur le Deck en Mode Bureau et en Mode Jeu). Détail : [docs/kinect.md](docs/kinect.md).
   Kinect Adventures! en mode titre (30/11) : plus de gel (périphériques D3D séparés), XNet de XAM démarré (export 80 par `XexGetProcedureAddress`,
   DPC des minuteries, lien « déterminé »), rappels `InsertCallback` relayés. Le 30/11 (nuit) : **intro, écran « espace de jeu » et copyright affichés en mode titre**
   (attente du jeu sur l'écouteur de notifications de XAM, handle `0xF9…`, servie par `kernel_ob.cpp`) ; profil connecté par `session.txt` ; travail GPU soumis avant chaque
   `InsertCallback` rendu et ses Resolve relus en mémoire invitée ; textures `k_16` / `k_16_FLOAT`. Le 1er/12 : textures 1D et `k_DXT3A_AS_1_1_1_1`, plans vidéo en flux
   jamais différés (fond et dessin de la pièce cohérents), « Exit To Dashboard » sans capteur termine le titre proprement (`ExTerminateTitleProcess` en mode titre) ;
   NUI du jeu démarrée 19 fois sur 19 (échec « 1 sur 3 » non reproduit). Reste : le menu, piloté par la Kinect, demande une personne suivie (capteur réel ou `rec4` ;
   `rec3` n'a aucun squelette suivi) ; textes superposés de l'écran « espace de jeu » (aucun effacement par le jeu, accumulation sous la vidéo transparente :
   comportement de la console à établir) ; 2 shaders NUI refusés par DXC.
   Détail : [docs/jeux.md](docs/jeux.md), section Kinect Adventures!.
   **Prochaine étape (2/12)** : enquête sur ce qui alimente le suivi de squelette (le Deck affiche « 0 suivi(s) » malgré 30 images/s de profondeur : codes `PsCam`
   25/33/35/36 sans données, paquet capteur synthétique, données d'étalonnage, modèle du suivi) ; vue Kinect noire et Hand Tracking du Kinect Tuner en dépendent.
   Détail et pistes : [docs/REPRISE.md](docs/REPRISE.md), « Prochaine session ».
Reportés à la demande de l'utilisateur : Blades (6770) et Metro (17559).
