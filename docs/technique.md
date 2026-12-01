# XenonDash : référence technique

Référence technique : architecture commune, construction, portage d'une version, noyau/HLE, jeux, profil, AppImage et Steam Deck, état par version.
À lire pour porter une version ou comprendre l'AppImage / SteamOS.
Correctifs datés du noyau : `historique/technique.md`.

Sommaire : Architecture commune ; Mise en place et construction ; Porter une nouvelle version ; Noyau et HLE : correctifs et causes ; XAM recompilé ; Lancer des jeux ; Contrôles ; Profil joueur, succès et contenu ; AppImage ; État par version ; Inventaire des fonctions ; Licences et ports de jeux ; Problèmes connus.

Document pour les développeurs : architecture commune, portage d'une version, noyau et HLE, profils, AppImage, état par version.
Utilisation : [README](../README.md). Reprise du travail : [REPRISE.md](REPRISE.md). Version prioritaire : **Kinect 2.0.13604** (rendu natif, XAM et HUD
recompilés) : [xam_recompile.md](xam_recompile.md), [ngpu_core.md](ngpu_core.md), [jeux.md](jeux.md). Les sections « Contrôles » et « Profil joueur » décrivent surtout le 6770 (HLE).

Recompilation statique de `dash.xex` en C++ par le runtime de XenonDash (`runtime/`, dérivé de [ReXGlue](https://github.com/rexglue/rexglue-sdk), lui-même dérivé de Xenia :
outil de codegen `rexglue` et bibliothèque `librexruntime`) et [XenonRecomp](https://github.com/hedge-dev/XenonRecomp).
Le dépôt ne contient **aucun fichier Microsoft** (firmware, XEX, polices, ressources), aucun jeu ni code généré : tout est fourni ou régénéré localement.

## Architecture commune

| Chemin | Contenu |
|---|---|
| `common/` | bibliothèque CMake OBJECT `xenondash_common` (les `REX_HOOK(__imp__...)` doivent être liés) partagée par toutes les versions : `xenondash::DashAppBase` (flash, `OnPreSetup`/`OnPostSetup`), profil, GPD/succès, contenu, entrées, audio silencieux, lanceur de jeux, redirection vers XAM, stubs noyau |
| `dashboards/<version>/` | un projet ReXGlue par version : manifeste, `overrides.toml` (généré, ne pas éditer), `dash_overrides.toml` (manuel), `src/` propre à la version, scripts de test. Le `CMakeLists.txt` générique compile tous les `src/*.cpp` |
| `ngpu_core/`, `native_gpu/` | noyau de rendu natif Vulkan et façades D3D ([ngpu_core.md](ngpu_core.md)) |
| `games/<TitleID>/` | recettes de jeux ([jeux.md](jeux.md)) ; `games.example.toml` : modèle du registre `games.toml` |
| `firmware/<version>/` | mises à jour système extraites (non versionné) ; modules flash XeBuilds dans `firmware/xebuild-<n>/` |
| `runtime/` | runtime (ex-dépôt `xenondash-sdk`, fusionné avec son historique le 2026-12-01) : `src/` (noyau HLE, système, codegen, audio, entrées, GPU émulé), `include/rex/`, `resources/templates/` (gabarits du codegen), `thirdparty/` (sous-modules externes : FFmpeg, SDL, fmt…) |
| `cmake/xenondash_runtime.cmake`, `tools/runtime.py` | construction automatique du runtime (empreinte des sources) et import de ses cibles par les projets CMake ; produits dans `out/runtime/` (non versionné) |
| `patches/` | historique des correctifs et `patches/xenosrecomp/` (série appliquée par `tools/build_xenosrecomp.sh`) |
| `tools/`, `work/` | outils Python/C++ ; sorties d'analyse (non versionné) |

Partagé : tout `common/`, le noyau de rendu, le gabarit `tools/templates/dashboard/`. Propre à une version : manifeste, bornes de fonctions, `version_stubs.cpp`, `diag_hooks.cpp`,
adresses des profils D3D. Les Dashboards ne communiquent avec XAM recompilé que par redirection sélective des imports ([xam_recompile.md](xam_recompile.md)).

## Mise en place et construction

Dépendances (Arch) : `clang cmake ninja libxi gtk3 libxss libxtst libpulse alsa-lib libxkbcommon xorg-server-xvfb`. Hors poste de développement : [compilation.md](compilation.md).

```sh
git clone --recursive <url du dépôt XenonDash> && cd XenonDash   # ou, après un clone simple : git submodule update --init --recursive
python3 tools/runtime.py ensure        # facultatif : le configure d'un Dashboard le fait (≈ 3 à 10 min la première fois)
cd dashboards/2.0.13604.0-xam          # assets/ à fournir (fichiers Microsoft, voir compilation.md)
python3 ../../tools/regen_xam_modules.py                              # codegen de dash.xex, XAM et modules XUI, ≈ 2 à 6 min
cmake --preset linux-amd64-relwithdebinfo && cmake --build --preset linux-amd64-relwithdebinfo -j12   # ≈ 10 min la première fois
./run_headless.sh 40 essai      # Xvfb + capture runs/essai.png ; DASH_AUDIO=nop : audio silencieux (common/src/null_audio.h)
python3 -m unittest discover -s tools/tests               # tests Python (depuis la racine) ; python3 tools/runtime.py test : tests catch2 du runtime
```

**Runtime : construction automatique.** Il n'y a plus de runtime « installé » ni de préfixe à maintenir. `tools/runtime.py` calcule une empreinte des sources de
`runtime/` (sha256 de `src/`, `include/`, `resources/`, `cmake/`, des `CMakeLists.txt`, des dépendances internes de `thirdparty/`, des commits des sous-modules, du compilateur et des
options) et, si elle diffère de `out/runtime/stage/fingerprint.json`, reconstruit le runtime (Ninja incrémental dans `out/runtime/build`, Release, `-march=x86-64-v2`) puis
installe ses produits dans `out/runtime/stage` (`bin/rexglue`, `lib/librexruntime.so`, paquet CMake, en-têtes). Les projets incluent `cmake/xenondash_runtime.cmake` avant
`generated/rexglue.cmake` : il appelle `runtime.py ensure` au configure, importe les cibles `rex::runtime` / `rex::rexglue` et déclare les sources du runtime comme
dépendances du configure, si bien qu'une modification de `runtime/` relance, au `cmake --build` suivant, le configure, la reconstruction du runtime et la recompilation ou
l'édition de liens du projet. `xd_runtime_beside(<cible>)` copie `librexruntime.so` à côté de l'exécutable (plus de `LD_LIBRARY_PATH`). Un seul runtime par copie du dépôt :
le Dashboard, ses modules `libdash_*.so` et les jeux en mode titre chargent la même bibliothèque dans un processus. `tools/recipe_build.py` le construit au besoin avant
de calculer la clé d'un jeu ; elle porte l'empreinte « codegen » (`runtime.py fingerprint --codegen` : sans les implémentations HLE du noyau, l'audio, le GPU, l'interface ni
les entrées) : une retouche du noyau ne refait que la compilation du jeu (`build.ok` porte l'empreinte complète), pas ses ~20 min de codegen. Outils annexes construits au besoin :
`tools/build_xexinfo.sh` (XenonRecomp épinglé `ddd128b` cloné dans `third_party/XenonRecomp`), `tools/build_xenosrecomp.sh` (`work/XenosRecomp-unified`).
Historique du runtime : `git log -- runtime/<chemin>` depuis la fusion, `git log <commit de fusion>^2 -- <chemin sans runtime/>` avant (les commits de l'ancien dépôt
gardent leurs identifiants : `7151265f`, `a5b04cc3`… cités dans la documentation restent valables).

Journaux : `out/build/<preset>/logs/` ; `--log_level=trace` pour tout voir. Sous Xvfb, RADV ne peut pas présenter (pas de DRI3) : lavapipe
(`VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json`, `MESA_VK_WSI_PRESENT_MODE=immediate`, via `DASH_ENV`), sinon la capture reste noire même si le rendu est correct.
Les touches XTest (`tools/xkeys.py`) demandent `XKEYS_HOLD=0.8` avec lavapipe (entrées lues à quelques images par seconde) ; le Dashboard ignore les appuis pendant ses animations.
Banc de test du Kinect : `tools/banc.py` ([banc.md](banc.md)).

## Porter une nouvelle version

Procédure de portage d'une version (Blades, Metro : reportés) : [historique/technique.md](historique/technique.md). Chaîne : `tools/port_dashboard.sh`.

## Noyau et HLE : correctifs et causes

Archivés : [historique/technique.md](historique/technique.md).

## XAM recompilé

Palier 2 du Dashboard 17559 (prototype, `dashboards/2.0.17559.0-xam/`) : `xam.xex` 17559 se recompile (`tools/codegen_module.py`, 19 972 fonctions, 906 imports noyau tous fournis par `librexruntime.so`) en module `[[modules]]`
(`libdash_xam.so`) ; `DASH_XAM_MODULE=1` charge `game:\xam.xex`, `=2` exécute en plus son point d'entrée (`0x81696AF0`, sept fils système). Bloquant mesuré : le premier fil système lit `0x274` (singleton non
initialisé : périphériques `Harddisk0\Partition1`, `Flash`, `Mu` et stubs noyau absents). Les imports du Dashboard sont liés au HLE à la compilation (`__imp__<Nom>`) : servir un import par XAM demande un `REX_HOOK_RAW`
qui appelle l'export (`XexModule::GetProcAddress`). L'architecture aboutie (13604, redirection par ordinal, paliers A à N5) est dans [xam_recompile.md](xam_recompile.md) ; le 17559 est reporté (Metro).

## Lancer des jeux

Code : `common/src/dash_launch.cpp`. Registre `<game_data_root>/games.toml` (modèle `games.example.toml`, relu à chaque ouverture) : `[game.<TitleID hexa>]` avec `name` et `native = "commande"` (+ `cwd`), `xenia = "chemin"`
(`--dash_xenia`, `DASH_XENIA`, `[xenia] command`) ou `recipe = "<dossier | default.xex | ISO>"` ; autres clés : `type` (`arcade` par défaut), `icon`/`spa`, `keep_ld_library_path`, `library = true` (jeux listés dans « My Games »).
La clé `disc` n'existe plus (simulation de disque supprimée le 2026-11-21 : `XamLoaderGetMediaInfo` rend « aucun média », `XamLoaderGetDvdTrayState` 2, notification `0x8000000D` jamais envoyée).
Déclencheurs : **F5** (liste du registre ; Back + Y à la manette), tout appel à `XamLoaderLaunchTitle`/`Ex` (titre retrouvé par un TitleID dans le chemin), `--dash_launch=<TitleID> [--dash_launch_delay=5]`.

**Mécanisme** : le Dashboard ne reste pas en veille (deux fenêtres Vulkan et deux pilotes audio bloquent). Il lance un superviseur détaché (`/bin/sh -c`, nouvelle session) et quitte (`_Exit`) ; le superviseur exécute
`( unset LD_LIBRARY_PATH; cd <cwd>; <commande> )` puis relance le même exécutable avec les mêmes arguments (sauf `--dash_launch*`) et `DASH_RETURNED_FROM=<TitleID>`. Le code de retour du jeu est sans importance ; le Dashboard repart
sur Games (état du profil sur disque) ; le jeu trouve seul ses bibliothèques. Journal : « LANCEMENT de ... », « superviseur : sh -c ... ». Les hooks remplacent `LaunchTitle`/`LaunchTitleEx` du runtime (qui terminait le Dashboard sans rien lancer).
Imports de lancement du 6770, disque réel, « My Games » et ArcadeInfo.xml : [historique/technique.md](historique/technique.md). Suite 13604 : [jeux.md](jeux.md).

## Contrôles

Manette : toute manette SDL. Clavier (positions QWERTY ; `common/src/dash_input.h`, remplace le mappage du runtime) : flèches = croix, Entrée/Espace = A, Échap/Retour arrière = B, X/Y, Q/E = LB/RB, 1/3 = LT/RT, Tab = Back,
P = Start (valide « Done » du clavier virtuel), WASD = stick gauche, Maj + flèches = stick droit, G = Guide, F5/F6 = liste et scan des jeux. Redéfinition : `--keybind_a=Return,Space`, `--keybind_right_shoulder=E`.

## Profil joueur, succès et contenu

Profil, GPD et contenu du 6770 (HLE) : [historique/technique.md](historique/technique.md). Le 13604 passe par XAM recompilé : [xam_recompile.md](xam_recompile.md).

## AppImage

`tools/make_appimage.sh 2.0.13604.0-xam` produit **`out/appimage/XenonDash-Kinect.AppImage`** (une seule AppImage ; le binaire vient de `out/build/native`, rendu natif sans plugin GPU). Contenu : `usr/bin/dash`, `librexruntime.so`,
`AppRun`, `.desktop`, icône, `games.example.toml`, scripts d'import (`port_dashboard.py` étapes `extract`/`assets`, `stfs.py`, `xex_resource.py`, `xzp_alias.py`, `xexinfo`, `dash_shaders.py`, `hud_shaders.py`, XenosRecomp, `dxc-linux`, `xxhsum`)
et la chaîne de recompilation des jeux. **Aucun fichier Microsoft.** Prérequis : Python 3, GPU Vulkan, FUSE 2 (sinon `APPIMAGE_EXTRACT_AND_RUN=1`), la mise à jour système officielle de la version.
**Premier lancement** : si `~/.local/share/xenondash/2.0.13604.0-xam/` n'a pas `dash.xex` + `.ready`, `AppRun` demande le chemin (zenity, kdialog ou console), lance `xenondash_import.py` (étapes `extract` + `assets`), génère les shaders SPIR-V
(`shaders/`, ≈ 20 s ; `--regen-shaders`), crée `profiles/` vide et `games.toml`, puis démarre avec `--game_data_root=<dossier>` ; journal `dash.log`. Options : `--import <chemin>`, `--modules <dossier>`, `--shrdres-xam`,
`--reimport`, `--data-dir`, `--games-dir`, `--help` ; `XENONDASH_DATA` change la racine. Tests : `tools/test_appimage.sh <version> xebuild-6770` (HOME temporaire, Xvfb + lavapipe), `dashboards/2.0.13604.0-xam/e2e_natif.sh`.
**Usage personnel uniquement** : le binaire contient une traduction du code Microsoft ; ne jamais versionner ni publier les AppImages.

**Journal de session et diagnostic (2026-12-01)**. Chaque lancement écrit **un** fichier `~/.local/share/xenondash/logs/xenondash-<date>-<pid>.log`
(`logs/latest.log` pointe dessus ; 10 gardés) : en-tête (AppImage, commit et empreinte du runtime lus dans `usr/share/xenondash/build`, système, glibc,
variables de session Wayland/X11, `VK_ICD_FILENAMES`), puis tout stdout/stderr de l'AppRun, de l'import et du Dashboard (lignes `[ngpu]`/`[hud]` du rendu
comprises : un `tee` sur un tube nommé), le code de sortie ou le signal du Dashboard (l'AppRun ne fait plus `exec` : il attend le fils), et enfin le journal du
runtime (`--log_file` dans `logs/.runtime-*`, `--log_flush_interval=1`, recopié à la fin). Un signal fatal écrit `*** XenonDash : plantage, signal …` et la pile hôte
(`common/src/crash_trace.cpp`, installé avant le gestionnaire du runtime qui lui chaîne les fautes qu'il ne traite pas ; `DASH_CRASH_TRACE=0`). Une sortie anormale
affiche une notification avec le chemin du journal. `XENONDASH_NO_LOG=1` : ancien comportement (`exec`, `dash.log` dans le dossier de données).
`--diag` : lance le Dashboard `XENONDASH_DIAG_SECONDS` (60 par défaut), l'arrête proprement (SIGTERM puis SIGKILL après 10 s), puis écrit
`logs/diag-<date>.txt` = résumé (processeur, mémoire, GPU DRM, `vulkaninfo --summary` s'il existe, libstdc++, `--kinect-check`, contenu des données et des
shaders, lignes clés) suivi du journal complet : **le fichier à envoyer**. L'image du tampon d'affichage à l'image 600 est aussi écrite (`diag-<date>-image.ppm`,
facultative). Côté rendu, toujours journalisés : surface (X11/Wayland, pilote vidéo SDL), paramètres de la swapchain (format, espace, mode de présentation,
alpha, usages), première image présentée, erreurs d'acquisition/présentation, et la **part de pixels non noirs** de l'image du noyau aux images 1, 10, 60, 300,
900 puis toutes les 3600 : « rendu noir » et « image qui n'atteint pas l'écran » se distinguent sans capture. La fermeture est attribuée (« Window close
requested by the window system » pour un vrai événement de fenêtre, « SDL quit request » pour SIGINT/SIGTERM ou fin de session).
**Banc RADV + Wayland sans session graphique** (poste de développement, GPU Renoir) : weston 15 extrait dans un dossier privé (paquets Arch `weston`, `libinput`,
`libevdev`, `mtdev`, `libwacom`, `seatd`, `libunwind`, `lua`, `libgudev` décompressés, rien d'installé), `WESTON_MODULE_MAP` vers ses modules,
`weston --backend=headless --renderer=gl --shell=kiosk-shell.so --debug` (rendu GL sur `/dev/dri/renderD128` : dmabuf annoncé, donc le WSI Wayland de RADV
fonctionne), client lancé avec `WAYLAND_DISPLAY=<socket> SDL_VIDEODRIVER=wayland VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/radeon_icd.json`, capture par
`weston-screenshooter`. Xvfb + RADV reste impossible (pas de DRI3).

### Steam Deck (SteamOS) — 2026-12-01

**Construire** (machine Arch) : `tools/make_appimage.sh 2.0.13604.0-xam` ; `BUILD_DIR=<chemin absolu>` prend un dossier de build hors de l'arbre (le binaire `dash`
et ses `libdash_*.so` — XAM, HUD, nuihud, signin, Guide…, tous embarqués), `AVATAR_BIN=<chemin>` l'éditeur d'avatar ; `--no-build-tools` (sans recompilation de jeux),
`--no-toolchain`. XenosRecomp vient de `tools/build_xenosrecomp.sh` (série `patches/xenosrecomp`, 0012 comprise). Rien de Microsoft ni de clé n'est embarqué.
**Portabilité** : glibc des ELF abaissée à `GLIBC_2.2.5` (`tools/appimage/glibc_compat.py`, seuil `GLIBC_MAX`), libstdc++ de compatibilité dans `usr/lib/compat`, toolchain dans `toolchain/real/bin` ; recompiler un jeu demande SteamOS >= 3.9. Mesures détaillées : [historique/technique.md](historique/technique.md).

**Recompilation de jeux depuis l'AppImage** (`Play Game`, ou `--build-game <ISO|dossier>` dans un terminal) : la toolchain embarquée (`toolchain/bin` = enveloppes qui posent
`LD_LIBRARY_PATH` pour les seuls outils ; clang, clang++, lld, cmake, ninja, pkg-config) compile contre un **sysroot** (`toolchain/sysroot` : en-têtes glibc, Linux,
libstdc++, X11, Vulkan, libusb, xxhash ; crt*.o, `libc.so`, `libm.so`, `libstdc++.so`, `libX11.so`, `libvulkan.so`, `libusb-1.0.so` et leurs dépendances), car SteamOS n'a
ni en-têtes ni éditeur de liens utilisables. L'AppRun pose `CFLAGS`/`CXXFLAGS=--sysroot`, `LDFLAGS=-fuse-ld=lld`, `CMAKE_PREFIX_PATH`, `PKG_CONFIG_LIBDIR`/`PKG_CONFIG_SYSROOT_DIR`.
Après l'édition de liens, `recipe_build.py` (`portable_bin`) copie les libstdc++ de compatibilité à côté du jeu si l'hôte en a besoin (`XD_COMPAT_LIBS`) et abaisse les
versions glibc au niveau de l'hôte (`XD_GLIBC_COMPAT`). **Mode titre** (jeu Kinect, XAM recompilé dans le processus du jeu) : l'AppRun pose `XD_XAM_LIBS=<AppImage>/usr/bin`
(modules recompilés) et `XD_XAM_DATA=<données du Dashboard>` ; l'AppImage embarque `common/`, `dashboards/2.0.13604.0-xam/src`, les en-têtes libmspack et les tables
d'exports du noyau (`runtime/src/kernel/*/export_table*.inc`) que le gabarit du jeu et `recipe_build.py` lisent, et le runtime précompilé (`out/runtime/stage` : `rexglue`,
`librexruntime.so`, en-têtes, paquet CMake, `fingerprint.json`), aux mêmes chemins que dans le dépôt (aucune reconstruction possible dans l'AppImage). Construction dans
`~/.local/share/xenondash/games/<TitleID>/<clé>/` comme sur le poste de développement (40 Go libres exigés, `XD_MIN_DISK_GB`).
**Sur le Deck** :
1. Mode Bureau ; copier `XenonDash-Kinect.AppImage` dans `~/XenonDash/` (à côté : le dossier `$SystemUpdate` ou le paquet de la mise à jour 13604, les polices) ;
   `chmod +x XenonDash-Kinect.AppImage` (ou Propriétés → Exécutable) ; double-clic. Premier lancement : import (plusieurs minutes, notifications).
2. Jeux : ISO, dossiers extraits (`default.xex`), GOD, XBLA dans `~/XenonDash/Games` (créé au premier lancement) ; F6 ou relance pour rescanner.
3. Kinect : le brancher avant le lancement ; si ses nœuds USB sont inaccessibles, XenonDash propose une ACL temporaire (mot de passe administrateur : le compte `deck`
   n'en a pas par défaut, en créer un avec `passwd` dans Konsole). Pour s'en passer en Mode Jeu : `./XenonDash-Kinect.AppImage --install-udev` une fois (règle
   permanente, à refaire si une mise à jour de SteamOS l'efface), ou lancer une fois en Mode Bureau (l'ACL tient jusqu'au débranchement ou au redémarrage).
   Détail : [kinect.md](kinect.md), « Accès au capteur sans règle udev ».
4. Steam : Steam → Ajouter un jeu → Ajouter un jeu non-Steam → Parcourir → choisir l'AppImage (filtre « Tous les fichiers ») ; il apparaît alors en Mode Jeu. Si FUSE manque :
   option de lancement `APPIMAGE_EXTRACT_AND_RUN=1 %command%`.
**Vérifié ici** (Arch, Xvfb + lavapipe) vs **à vérifier sur le Deck** : voir [historique/reprise-2026-12.md](historique/reprise-2026-12.md) (faits du 1er/12). Build du 1er/12 : 203 598 328 octets
(195 Mo, 733 Mo décompressée : toolchain ~450 Mo dont sysroot ~62 Mo), sha256 `d8b383fe…6108c9b`. Kinect Adventures! construit depuis l'AppImage extraite, `/usr/include`
masqué (espace de noms), cache vide : codegen générique 66 077 fonctions, 793 shaders, compilation et édition de liens au sysroot, test d'amorçage passé.

## État par version

| Version | État | Notes |
|---|---|---|
| **2.0.13604.0 (Kinect)** | **prioritaire** : projet `dashboards/2.0.13604.0-xam`, XAM recompilé par défaut, rendu natif, HUD, profil, Guide, avatar, jeux | codegen 32 640 fonctions (10 cibles non résolues, 407 par pointeur) ; paquet `su20076000_00000000` avec `$flash_dash.xex` et `$flash_xam.xex` complets ; `DASHUSER:\ThematicSkin`/`VisionEffect` absents ; suite : [xam_recompile.md](xam_recompile.md), To-Do de [PLAN.md](../PLAN.md) |
| 2.0.6770.0 (Blades) | OK en HLE, rendu natif possible (`-DDASH_NATIVE_GPU=ON`) ; reporté | 24 669 fonctions ; XAM 6770 = base 1888 indéchiffrable + delta : XAM reste HLE ; `shrdres.xzp` pris dans la 17559 puis converti ; un profil local, pas d'écran de connexion |
| 2.0.17559.0 (Metro) | palier 1 OK (HLE, interface Metro, profil, lancement de Skate) ; variante `-xam` en prototype ; reporté | 38 105 fonctions, 516 imports XAM, 284 imports noyau ; noms de fuseau laissés vides (plantage de Clock, [REPRISE.md](REPRISE.md)) ; A sur « Play Skate » : scène vide ; onglets du hub non vérifiés |
| 2.0.6717.0 | OK (Games, Achievements, Played Games) | continuation de funclet `finally` `0x9222D1B0` déclarée (sans elle : `FATAL Unresolved call`) |
| 2.0.7258.0 | partiel : démarre, tuiles, profil détecté | import sans thunk (`XamVoiceSubmitPacket`) ; écran de profil derrière « Sign In » non géré |
| 2.0.5759.0, 2.0.4532.0 | partiel : écran noir | déréférencement nul (`0x8`) pendant l'initialisation XUI après le 2e `XamProfileCreateEnumerator` (`sub_9226CE00`) ; `media:\gamercrd.xzp` absent |
| 2.0.2255.0 | impossible | deltas `.xexp` sur la base 1888 chiffrée, sans clé |

Portage du 13604 : `tools/port_dashboard.sh firmware/2.0.13604.0 2.0.13604.0` (paquet `su20076000_00000000`, sha256 `a2e9b70c…`), 3 itérations de codegen, aucun stub d'import supplémentaire, ≈ 4 min ;
aucune correction de `common/` ni du runtime n'était nécessaire au départ (les stubs et le correctif DPC du palier 17559 suffisaient). Écran de départ : blades Welcome, Xbox LIVE, My Xbox, Game Library.
Ces versions restent en l'état (une version par interface : Blades 6770, Kinect 13604, Metro 17559). Polices et modules flash des versions Blades : archive XeBuilds (`--flash-dir`) ; 5759 et 4532 empruntent ceux de 6717.

## Inventaire des fonctions

`python3 tools/function_inventory.py <module> --summary|--find <adresse|préfixe>|--role <rôle>|--top N|--top-calls N|--tsv|--json` (modules `dash`, `xam`, `dash/hud`, `dash/signin`, `dash/createprofile`, `dash/gamerprofile`,
`dash/deviceselector`, `dash/ximecore`, `dash/vk`) classe les fonctions du code généré par rôle (imports noyau ou graphe d'appels) et donne les appelants. Dashboard 13604 : 32 640 fonctions, 129 fichiers générés ; 20 257 « divers »,
6 167 feuilles muettes, 2 268 appels virtuels. Tables non versionnées. Points d'entrée connus du 13604 : `0x9218EAB0` présentation (appelle VdSwap), `0x921AE620` boucle de rendu/événements (`ExCreateThread`, contexte `0x40004F18`),
`0x92172B48` pilote d'image, `0x92173B80` entrée de la pompe, `0x9217F108` trampoline de fil invité. Les noms établis sont aussi dans `symbols/2.0.13604.0/` ([ghidra.md](ghidra.md)).

## Licences et ports de jeux

Fusion des ports (inventaire de novembre 2026) : XenonDash est **GPL-3.0** (`LICENSE`) car il reprend le code de Skate1Native (GPL-3.0, lui-même dérivé d'UnleashedRecomp);
composants MIT/BSD/zlib/Apache-2.0 et FFmpeg/libmspack (LGPL) compatibles, avis dans `ngpu_core/THIRD_PARTY.md`. Les fichiers Microsoft, EA, RedLynx et `generated/` ne sont jamais versionnés ni distribués. Skate1Native
et Trials reposent sur ReXGlue 0.10.0 (`c94f5eb`) : leurs correctifs sont dans `runtime/` (voir « Runtime unifié »). Le rendu de Skate est devenu `ngpu_core` ([ngpu_core.md](ngpu_core.md)) ; les recettes, le moteur
`recipe_build.py` et la recompilation générique : [jeux.md](jeux.md). Décision : zéro émulation, un jeu sans rendu natif est refusé.

## Problèmes connus

- `0x9222D378 -> 0x9222D328` (6770) : retour d'un funclet `catch` dans sa fonction parente, non géré (seulement si une exception C++ est levée) ; une exception C++ du Dashboard reste fatale (`RtlUnwind` absent du runtime).
- Lavapipe : le GPU émulé se bloque sur un fence après quelques changements d'onglet ; non observé sur vrai GPU.
- `XboxKrnlBaseVersion` (variable noyau) non implémentée. Stubs : `XGetAudioFlags`, `HalGetCurrentAVPack` (écrit pour 13604 dans `kernel_video_output.cpp`), messages XMP du HLE (dans `-xam`, ceux du Dashboard vont à XAM).
- Icônes partagées (Ⓖ, boutons, zones) du 6770 : celles du XAM 17559, plus récentes que la 6770 (les originales sont dans le `xam.xex` de base 1888, déchiffrable avec la clé XEX1).
- 13604 natif : pas de superposition ImGui (lanceur F5, succès de remplacement non affichés) ; progression de construction par une boîte de XAM ; shaders et limites du rendu : [ngpu_core.md](ngpu_core.md).
- 17559 (Metro) : plantage de Clock avec des noms de fuseau renseignés, cause non trouvée ([historique/reprise-2026-12.md](historique/reprise-2026-12.md), « Faits récents »).

Historique détaillé avant condensation :
- `git show d96c252:docs/technique.md`
- `git show d96c252:docs/fusion_ports.md`
- `git show d96c252:docs/inventaire_dashboard.md`
