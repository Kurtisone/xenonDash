# XenonDash

Le Dashboard de la Xbox 360 (l'interface Kinect : Welcome, Xbox LIVE, My Xbox, Game Library) qui tourne **nativement sous Linux**, sans émulateur,
avec une bibliothèque de jeux qui se remplit toute seule et des jeux recompilés pour votre machine au premier lancement.

> **Projet en développement.** Le Dashboard Kinect (2.0.13604) s'affiche et se pilote ; Skate est validé de bout en bout, d'autres titres sont en cours.
> XenonDash n'est affilié ni à Microsoft ni à Xbox. Il ne contient **aucun fichier Microsoft ni aucun jeu** : vous fournissez les vôtres.

## Ce qu'il vous faut

- Un PC **Linux x86-64** avec un **GPU Vulkan** (pilotes à jour) ; 16 Go de mémoire vive recommandés pour recompiler les jeux.
- Pour recompiler des jeux : `python3` (3.11 ou plus) ; `clang`, `cmake` et `ninja` sont fournis dans l'AppImage (Steam Deck : SteamOS 3.9 ou plus). Pour importer le Dashboard : `python3` seul.
- **FUSE 2** pour lancer l'AppImage ; sinon `APPIMAGE_EXTRACT_AND_RUN=1`.
- **Vos propres fichiers** : la mise à jour système officielle 2.0.13604 (dossier `$SystemUpdate` ou paquet `su20076000_00000000`), facultativement les modules et polices de la flash, et vos jeux.

## Installer et lancer

1. Récupérez `XenonDash-Kinect.AppImage` et rendez-la exécutable (`chmod +x`).
2. Lancez-la. Au premier lancement, elle prend la mise à jour système posée à côté d'elle (dossier `$SystemUpdate`, paquet `su20076000_00000000` ou leur `.zip`), sinon demande où elle se trouve (fenêtre `zenity`/`kdialog`, sinon le terminal), l'importe, génère les shaders (une vingtaine de secondes)
   et crée le dossier de jeux `~/XenonDash/Games`. Ensuite, elle démarre directement.
3. Données (profil, import) : `~/.local/share/xenondash/2.0.13604.0/`. Journaux : `~/.local/share/xenondash/logs/xenondash-<date>-<pid>.log` (les 10 derniers, `latest.log` = le dernier).

En ligne de commande : `--import '/chemin/vers/$SystemUpdate'`, `--help`, `--reimport` (profils conservés), `--data-dir`, `--games-dir`, `--regen-shaders`,
`--diag` (un seul fichier de diagnostic à envoyer), `--kinect-check`. Toute autre option est transmise au Dashboard (ex. `--no-fullscreen` pour démarrer en fenêtre).

## Ajouter des jeux

Déposez-les dans `~/XenonDash/Games` (ou `XENONDASH_GAMES_DIR`) : dossier extrait avec `default.xex`, `.xex`, ISO, paquet XBLA, Games on Demand. Vos fichiers ne sont jamais modifiés ; une image (ISO, XBLA, Games on Demand) est extraite dans le cache au premier **Play Game**.
Le Dashboard les repère au démarrage (**F6** relance l'analyse) et ils apparaissent dans la **Game Library**.

Pour lancer : Game Library, le jeu, **A**, **Play Game**. Au premier lancement, le jeu est **recompilé pour votre machine** (10 à 20 minutes, environ 1 Go par jeu ; il faut 4 Go libres, plus la taille de l'image si le jeu en est une) ; une notification annonce qu'il est prêt : sélectionnez-le de nouveau pour jouer. Le Dashboard revient
quand vous le quittez. Un jeu non rendu nativement est refusé avec une explication : aucun repli sur un émulateur. Journal : `~/.local/share/xenondash/games/<TitleID>/<clé>/build.log`.

## Ce qui marche

| | État |
|---|---|
| Dashboard Kinect : hub, My Xbox, Xbox LIVE (hors ligne), Game Library, succès, navigation | fonctionne |
| Console Settings > Display : résolutions détectées sur votre écran (jusqu'à 20 modes, dont 3440x1440, 5120x1440...), plus des modes de chaque format (4:3, 16:10, 16:9, 21:9, 32:9) : la forme de l'image suit le mode choisi à la ligne « Screen Resolution » (image étirée à cette forme) et ce choix est gardé au relancement ; « Screen Format » reste grisé en HD, comme sur console | fonctionne au banc ; à confirmer sur Steam Deck. Le dessin se fait à la résolution choisie (jusqu'à trois fois 1280x720, par exemple 2560x1440 pour 5120x1440), dans le Dashboard comme dans les jeux lancés depuis lui ; un écran plus large que 16:9 reçoit une image étirée, pas un champ de vision élargi ; la ligne « Window Mode » (à la place de « Reference Levels », toutes langues) choisit fenêtré / sans bordures / plein écran, `F11` fait de même |
| Profil local, création de profil et connexion comme sur console (clavier virtuel, fenêtres XAM) | fonctionne (hors ligne) |
| Guide (bouton Xbox, `G`, ou Back+Start sous Steam), « Éteindre la console » (quitte le Dashboard), icône Gamerscore, avatar et éditeur d'avatar | fonctionne (au banc ; extinction, éditeur et Back+Start à confirmer sur Steam Deck) |
| Capteur Kinect (modèle 1414) | images reçues et joueur suivi sur Steam Deck ; gestes et menus Kinect en cours de validation |
| Bibliothèque : dossiers, XEX, XBLA | fonctionne ; ISO et GOD vérifiés sur fichiers de test seulement |
| Jeux : Skate | fonctionne ; Kinect Adventures! : jouable au banc avec un joueur simulé (les cinq activités), à confirmer avec un vrai capteur et sur Steam Deck ; Trials Fusion : expérimental (la course s'affiche au banc ; rendu encore incomplet et cadence basse ; à confirmer sur Steam Deck) |
| Xbox LIVE, achats, succès en ligne ; Dashboards Blades (6770) et Metro (17559) | indisponibles ; non prioritaires |

## Contrôles

Manette SDL (Xbox, DualShock, DualSense...) directement. Clavier, positions QWERTY physiques (AZERTY : `A` à la place de `Q`) :
| Touche | Manette | Touche | Manette |
|---|---|---|---|
| `Espace`, `Entrée` | **A** | `Q` / `E` | LB / RB |
| `Retour arrière`, `Échap` | **B** | `1` / `3` | LT / RT |
| `X` / `Y` | X / Y | `Tab` | Back |
| Flèches | croix | `P` | **Start** (valide « Done ») |
| `WASD` (AZERTY `ZQSD`) | stick gauche | `Shift` + flèches | stick droit |
| `G` | **Guide** | `F6` | rescanner les jeux |
| `F11` | mode de fenêtre : fenêtré, sans bordures, plein écran (retenu) | | |

Plusieurs manettes : chacune pilote le Guide, le clavier virtuel et les boîtes ; le bouton Guide (bouton Xbox) de n'importe laquelle ouvre le Guide, et le referme.
**Steam / Steam Deck** : Steam garde le bouton Steam pour lui. Quand Steam tourne (jeu lancé depuis Steam, ou processus `steam`), **Back + Start** tenus ensemble valent bouton Guide (`--guide_chord_steam=false` pour le retirer). Sur Deck, un clavier à l'écran (Steam + X) ou une touche assignée dans Steam Input donne `F11`. `Entrée` envoie **A**, pas Start. Redéfinition : `--keybind_a=Return,Space`, `--keybind_right_shoulder=E` (noms à respecter, majuscules comprises : `Space`, `Return`, `Backspace`, `Tab`, `Escape`, `Down`...).

## En cas de problème

- **Écran noir** : `--regen-shaders` ; vérifiez Vulkan (`vulkaninfo`). **L'AppImage ne démarre pas** : `APPIMAGE_EXTRACT_AND_RUN=1 ./XenonDash-Kinect.AppImage`.
- **Un jeu n'apparaît pas** : vérifiez le dossier, **F6**, puis le journal le plus récent (`logs/latest.log`). **La construction échoue** : `build.log`, `python3`, mémoire et espace disque.

## Usage et licence
Licence **GPL-3.0** (`LICENSE`). Les fichiers importés et les programmes générés à partir d'eux (Dashboard et jeux recompilés) contiennent une traduction de code propriétaire : usage
personnel uniquement, ne les partagez pas. Utilisez du contenu dont vous êtes propriétaire.

## Crédits

XenonDash s'appuie sur le travail d'autres personnes. Merci à elles.

**Runtime** (`runtime/`) : fork indépendant de [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk), fondé par [Tom Clay (tomcl7)](https://github.com/tomcl7). Licence BSD 3 clauses (`runtime/LICENSE`).

- Principaux contributeurs de ReXGlue : [Loreaxe](https://github.com/Loreaxe) (Linux), [mystixor](https://github.com/Mystixor) (Windows), [Graine25 / Rien Gupta](https://github.com/Graine25) (soutien), [Carlos Estrague (mrcmunir)](https://github.com/mrcmunir) (Linux, ARM64), [sanjay900 / Sanjay Govind](https://github.com/sanjay900) (Linux, SDL), [Toby](https://github.com/TbyDtch) (soutien), [Roxxsen](https://github.com/Roxxsen) (intégration continue).
- Autres auteurs de ses commits : Alex Abbatiello, Bastian, beeeeswax, bomabomabomaboma, Cioscos, CradleKing24, datamothra, David (Creesic), dcmpbass, Dean K Pearce, dnb4ever, Dwreck, Dyotson, etonedemid, Fancy2209, gtguerreiro-max, Harrison Holgate, Igynx, ihatecompvir, jnack, Joseph Lee, LaLemniscata, Marco Andronaco, Mathieu Rancourt, Mavis, Minositu, mkalkhoven-po, Natan822, Paulo Gabriel Da Silva, perneky, RapidSamphire, Richard M, Ryan Fisher, scrieve, Simon3Sarkis, SolarCookies, The Great Wizard Azkali, theTwister, thorgny, Tiago Lima, tuhana, Twister, Tyler, Tzeentchnet, Ultra TM, Vi., WizardOfWor1969, Wolfie, YoshiCrystal9.

**Travaux dont le projet est issu ou inspiré**

- [Xenia](https://xenia.jp) (Ben Vanik et les contributeurs du projet) : fondation du runtime.
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) et le [recompilateur de rexdex](https://github.com/rexdex/recompiler) : recompilation statique de la Xbox 360.
- [XenosRecomp](https://github.com/hedge-dev/XenosRecomp) (MIT) : traducteur de shaders, repris et modifié dans `xenosrecomp/` (détail : `xenosrecomp/ORIGIN.md`) ; Skate1Native (GPL-3.0) pour l'un de ses correctifs.
- [OpenKinect / libfreenect](https://github.com/OpenKinect/libfreenect) : connaissance du protocole du capteur Kinect.

Les bibliothèques reprises ou liées (`runtime/thirdparty/`, `xenosrecomp/thirdparty/`) gardent leurs auteurs et leurs licences.

## Pour les développeurs

Compiler, porter une version, XAM, rendu natif, reprise du travail : [CLAUDE.md](CLAUDE.md) (carte de la documentation), [docs/REPRISE.md](docs/REPRISE.md) et [PLAN.md](PLAN.md) (décisions, To-Do).
Un seul dépôt : `git clone --recursive`, le moteur de recompilation (`runtime/`) se construit tout seul au premier build ([docs/technique.md](docs/technique.md)). Les documents de `docs/` sont écrits en notation dense, pour des agents.
