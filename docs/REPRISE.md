# Reprise du projet par une autre session ou un autre modèle

Ce document permet de reprendre le travail sans l'historique de conversation. Dernière mise à jour : 2026-12-01.
**Dépôt unique (1er/12)** : l'ancien dépôt `xenondash-sdk` est fusionné dans `runtime/` (historique conservé) ; plus de sous-module SDK, de `sdk/` installé ni de
`XD_SDK`. Le runtime se construit seul quand ses sources changent (`tools/runtime.py`, empreinte ; `cmake/xenondash_runtime.cmake`) : voir [technique.md](technique.md),
« Mise en place et construction ». Après un `git pull` de cette fusion dans une copie existante : `git submodule sync && git submodule update --init --recursive`,
puis supprimer à la main `sdk/`, `sdk-unified/` et `third_party/xenondash-sdk/` (non versionnés désormais).
**Deck, « freeze après la connexion au profil » (1er/12 au soir) : cause trouvée et corrigée.** Reproduit au banc en environnement frais
(HOME neuf, import, création du profil par le Guide, déconnexion, puis **My Xbox > Sign In > tuile du profil**, le chemin du Deck) : `dash.xex`
(`sub_92316428`) appelle `XamUserLogonEx` puis `XamShowSigninUIp` et attend « interface ouverte » (`0x923165D8`) puis « interface fermée »
(`0x923165F4`) en ne faisant que redessiner. Notre `XamIsUIActive` (HLE + « pile de scènes +36 au-dessus du repos ») valait **1 en permanence** :
le repos appris au démarrage tombe à 0 quand la boîte d'erreur de démarrage du HUD se ferme, puis la pile revient à 1 (HUD rechargé). Le
Dashboard restait donc dans la seconde boucle : images présentées, touches ignorées. Mesure (`DASH_UIACTIVE_TRACE=1`) : l'export de XAM
(`0x81BFCB8C`, +164 de l'état UI) vaut 0 au repos, 1 pendant signin. Correctif : `XamIsUIActive` du Dashboard = HLE OU cet export
(`DASH_UIACTIVE_SCENES=1` rétablit l'ancien critère) ; le mode titre garde la pile de scènes. Vérifié : connexion par le hub → My Xbox connecté
avec l'avatar. Le banc précédent connectait par le Guide (scène visible), d'où l'absence de reproduction.
**Kinect Tuner du Dashboard** (System Settings > Kinect Settings > Kinect Tuner, `sub_92305A70`, mode `0x840000`) : partait au HLE du runtime
(retour 0, rien d'affiché ; journal du Deck « XamShowNuiTroubleshooterUI : appel 1 par HLE »). Redirigé par défaut vers XAM recompilé : le
Tuner s'ouvre (menu, Sensor Position), sa fermeture rend la main. Celui du Guide passait déjà par XAM.
**Nouveaux journaux toujours actifs** : `[gel]` (un appelant régulier de `XamIsUIActive` muet depuis 8 s pendant qu'un autre appelle encore :
boucle d'attente de `dash.xex`, avec masque +0, pile +36 et export +164 de XAM ; puis `[gel] reprise`), `[nui] trame de squelettes`
(états de suivi des 6 squelettes de la trame lue par `dash.xex`, à chaque changement du nombre de suivis et toutes les 60 s) : dira si le
capteur réel du Deck suit l'utilisateur, condition supposée de la silhouette dans la vue Kinect (cadre noir, hypothèse non prouvée).
AppImage de ce correctif : `~/XenonDash/XenonDash-Kinect-deck.AppImage` (203 618 808 octets, sha256 `362b2003…eabef9`) ; testée sous
Xvfb + lavapipe (connexion par le hub OK, `[nui]` présent, aucun `[gel]`) ; banc RADV/weston non disponible sur la machine. Suite du banc : 10/10.
Ancien constat (diagnostic du Deck), « cadre noir après la sélection du profil » : non reproduit. Banc RADV + Wayland réel (GPU Renoir de la machine de
développement, weston 15 headless extrait hors système, voir [technique.md](technique.md), AppImage) : Welcome, Guide, connexion par le Guide (X puis A), My Xbox
connecté avec l'avatar, rejeu Kinect `rec2` : tout s'affiche (95-99 % de pixels non noirs). Seul élément noir : la vue Kinect en bas à droite (silhouettes des seuls
joueurs suivis, voir [kinect.md](kinect.md)) ; c'est peut-être le « cadre noir » observé. Trouvé et corrigé : sous Wayland, le FIFO de Mesa (fifo-v1/commit-timing)
pouvait bloquer `vkAcquireNextImageKHR` 22 s dans le thread du Dashboard (attente désormais bornée à 100 ms, repli MAILBOX + cadence de 60 Hz). Établi depuis le journal du
Deck : B (0x2000) ne quitte pas ; « Window closing » = fermeture de la fenêtre ou signal (désormais attribuée) ; `ReadProfileSettingsEx` xuid 0 → 0x57 existe aussi au banc
(sans effet visible) ; la boucle du Dashboard tournait encore (pas de gel ni de plantage). Il manque les lignes `[ngpu]` du Deck (stderr non journalisé jusqu'ici) :
**prochaine étape = le fichier de `XenonDash-Kinect.AppImage --diag`** (`~/.local/share/xenondash/logs/diag-<date>.txt`). Commande vocale « Xbox » : hors de portée
(aucun flux audio du capteur ; détail et étapes dans kinect.md). AppImage de cette branche : `fe13ccd2…` (203 610 616 octets, commit `353fa51`, runtime
`010af944…`), testée 60 s sous Xvfb + lavapipe (My Xbox, 0 `[error]`, shaders réutilisés au 2e lancement) et en `--diag` sous weston + RADV.
**Kinect (29/11)** : capteur réel servi en natif, voir [kinect.md](kinect.md) et PLAN To-Do 10. XAM voit le capteur prêt, `dashnui.xex` traite les images à 30 i/s,
Guide Kinect, Kinect Hub et Kinect Tuner recompilés. En attente de l'utilisateur : enregistrement `rec4` (personne suivie). Nettoyage du disque le 29/11 :
dossiers `out/` de la copie principale supprimés (recompiler avant usage), copies de banc et bacs à sable `work/` (`unified-test`, `lotC`, `xamproj`, …) supprimés.
**Kinect Adventures! en mode titre (30/11)** : intro, écran « espace de jeu » et copyright affichés (≈ 45-55 i/s sous lavapipe), profil connecté par
`session.txt` ; le menu attend un joueur Kinect suivi : à valider capteur branché, une personne devant (ou rejeu `rec4`, `rec3` n'a aucun squelette suivi). État, causes corrigées
et pistes dans [jeux.md](jeux.md) (section Kinect Adventures!). Lancement de vérification : `printf 'xuid0=<XUID>\n' > ~/.local/share/xenondash/xam/session.txt`, puis dans
`~/.local/share/xenondash/games/4D5308ED/<empreinte>/bin` : `env -u LD_LIBRARY_PATH VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json [DASH_KINECT_REPLAY=work/kinect/rec4] ./xdgame`. Construction : `tools/recipe_build.py build <iso> --stages scaffold,compile,bootstrap` (le cache « à jour » ne voit pas un changement
de `common/`) ; lancement sous Xvfb avec lavapipe (`VK_ICD_FILENAMES=.../lvp_icd.json`) ; RADV sous Xvfb perd sa surface et le processus meurt (erreur X).
Changements de `common/` qui touchent aussi le Dashboard : DPC des minuteries `KeSetTimer(Ex)` réellement mis en file, `NicGetLinkState` = `0x10000` (XNet de XAM passe en « pas de câble »),
attentes `NtWaitFor*` sur les handles `0xF9…` des objets de XAM (`kernel_ob.cpp`) ; `ngpu_core` : textures `k_16` / `k_16_FLOAT`.
Le 1er/12 (même branche) : `ngpu_core` lit les textures 1D et `k_DXT3A_AS_1_1_1_1`, ne diffère plus une texture réécrite dans les 8 dernières images (vidéo en flux ; touche
aussi Skate et le Dashboard) ; `ExTerminateTitleProcess` termine le titre en mode titre (« Exit To Dashboard » sans capteur). NUI du jeu démarrée 19 fois sur 19.
Ouverts : textes superposés de l'écran « espace de jeu » (le jeu n'efface jamais sa cible, la vidéo est un calque transparent : comparer à la console), menu à valider
avec une personne devant le capteur. Diagnostics : `DASH_NGPU_CLEARLOG=1`, `DASH_NGPU_DRAWTEX=<s>` (+ `DASH_NGPU_DRAWTEX_VERTS=1`), `DASH_NGPU_TEXLOG=1` (reports
`[tex deferred]`), `DASH_KINECT_ARRIVAL_DELAY_MS`, `DASH_TRACE_XEXLOAD=1`. Détail : [jeux.md](jeux.md).
**État bref** : AppImage `XenonDash-Kinect.AppImage` validée sur le Steam Deck (27/11) : hub, Guide, connexion et création de profil, clavier virtuel, plusieurs manettes, bibliothèques,
Clock, résolution, succès et toasts par XAM. Le 28/11 : **Customize Avatar ouvre le vrai éditeur `AvatarEditor.xex` recompilé** (second exécutable `avatar`, aller-retour par le superviseur,
validé au banc et depuis l'AppImage, à vérifier sur le Deck), icônes de ses grilles nettes, retour sur My Xbox ; paramètres système persistants (`xconfig.toml` dans le dossier
de données, langue appliquée). Corrigés le 27/11 au soir, à vérifier sur le Deck : boîte « mise à jour » à la connexion (question Xbox LIVE de signin, réponse Non automatique)
et avatar choisi non relu pour un profil de la seconde manette. Ouverts en tête : profil de la seule manette 2 absent du hub, toast « signed out » absent (PLAN, To-Do 1 et 2).
Détail avant condensation : `git show d96c252:docs/REPRISE.md`.

## Comment reprendre

Ordre de lecture : ce document, la section To-Do de [PLAN.md](../PLAN.md), puis [xam_recompile.md](xam_recompile.md) (XAM, HUD, profil, avatar, Guide), [ngpu_core.md](ngpu_core.md) (rendu), [jeux.md](jeux.md)
(bibliothèque, lancement, recettes), [technique.md](technique.md) (architecture, portage, AppImage), [compilation.md](compilation.md) (build), [ghidra.md](ghidra.md) (décompilation). `git log --oneline | head -40` pour le dernier état.
Notes d'agents non versionnées : `work/notes/`. Objectif en cours : le Dashboard Kinect reste dans l'interface Xbox (plus de fenêtres ImGui) avec les vraies fenêtres du HUD de XAM ; **rendu natif, zéro émulation**
(Xenia et `--gpu_plugin=xenos` seulement comme oracle de comparaison). Blades (6770) et Metro (17559) : à la demande de l'utilisateur.

## Carte de la documentation

| Document | Contenu |
|---|---|
| [../README.md](../README.md) | utilisateurs : installation, jeux, contrôles, dépannage |
| [../PLAN.md](../PLAN.md) | objectif, décisions, phases P0 à P8, **To-Do** (seule liste du projet) |
| [REPRISE.md](REPRISE.md) | ce document : règles, méthode, pièges |
| [technique.md](technique.md) | architecture commune, portage d'une version, noyau et HLE, profils, AppImage, état par version, inventaire des fonctions |
| [compilation.md](compilation.md) | build : runtime (automatique), codegen, Dashboard, conteneur, AppImage, banc visuel |
| [xam_recompile.md](xam_recompile.md) | XAM, HUD et modules XUI 13604 recompilés : architecture, paliers, correctifs, profil, Guide, avatar |
| [ngpu_core.md](ngpu_core.md) | noyau de rendu natif Vulkan, façades D3D (6770, 13604, HUD), shaders, parité mesurée |
| [jeux.md](jeux.md) | bibliothèque, formats, lancement, recettes, recompilateur générique |
| [ghidra.md](ghidra.md) | projet Ghidra de XAM et de `dash.xex` : noms partagés, décompilation (aussi `dashnui`, `nuihub`, `nuifirstuse`) |
| [kinect.md](kinect.md) | capteur Kinect natif : pilote hôte, HLE noyau, `dashnui.xex` recompilé, variables, pièges |

Interfaces du Dashboard (les confondre fausse la documentation) : **Blades** 2.0.1888 à 6770, **NXE** 2.0.7357 à 9199 (aucune version portée), **Kinect** 2.0.12611 à 13604, **Metro** 2.0.14699 à 17559.
Le 2.0.13604 est un **Kinect**. `dashboards/2.0.13604.0-xam` est la seule variante (depuis le 2026-11-26, XAM recompilé par défaut ; `main.cpp` pose `DASH_XAM_MODULE=2` et `DASH_PROFILE_MODE=xam`, HLE du runtime en repli).
Règle : le README reste court et destiné aux utilisateurs ; tout détail technique va dans `docs/`.

## Règles de l'utilisateur

- **Lecteur CD vide et muet** : aucune simulation de disque (supprimée le 2026-11-21 : `disc = true` ignoré, `XamLoaderGetMediaInfo` rend « aucun média », `XamLoaderGetDvdTrayState` 2). Les jeux passent par le dossier de jeux.
- Commits **uniquement sous son nom** (Kurtisone, noreply GitHub), **jamais de Co-Authored-By ni de lien de session**. Le runtime (`runtime/`) se commite avec le reste du dépôt.
- Aucun fichier Microsoft, de jeu, shader traduit, capture ou binaire dans le dépôt (`generated/`, `out/`, `work/` sont ignorés).
- Pas de clés de console fabriquées, pas de contournement de protection de contenu : profil local hors ligne, données de test.
- Confirmer avant toute action destructrice ou sortante (force-push, suppression, publication).

## Méthode

- Établir la cause avec preuves avant de coder (gdb en lot, watchpoints sur les alias mémoire, `--log_flush_interval=1`, traces par `REX_HOOK_RAW`). Code PowerPC : `tools/ppc_dis.py` ; fonctions D3D : `tools/d3d_match.py`.
  **Chaque hypothèse se mesure avant d'être annoncée ; une hypothèse réfutée se retire du dossier.**
- **Banc** `tools/banc.py` (`start`, `keys`, `shot`, `wait`, `cpu`, `grep`, `stop`) : lance le Dashboard Kinect (ou une autre version avec `--build`, `--unset DASH_XAM_MODULE --unset DASH_PROFILE_MODE` pour 6770/17559) comme l'AppImage,
  sur une COPIE du dossier de données et une COPIE de la bibliothèque (`XENONDASH_LIBRARY_DIR` : sinon le scan réécrit `~/.local/share/xenondash/library`), Xvfb sans pointeur, arrêt par PID. `cpu` : charge par fil (écarter `llvmpipe-*`).
  Plantage sans trace : `start --gdb` écrit dans `out.log` la pile du fil fautif, l'instruction et les registres ; `--gdb-pre F` (commandes avant le lancement, points d'arrêt, surveillance matérielle), `--gdb-x F` après la pile.
- **Suite** `tools/banc_suite.py run` (~4 min, code de sortie 0/1) : parcours fixe (Welcome, My Xbox, Game Library, Video Library, Console Settings, Screen Resolution, Guide, Sign In, Guide connecté), captures comparées aux références,
  journal (aucun `*** STOP` ni `[fibre]`, découverte de l'affichage présente, aucune ligne `[error]` hors `ERROR_ALLOWED`, vide : une erreur est un défaut à corriger ou un cas normal à journaliser plus bas), charge par fil après fermeture du Guide.
  Le rendu lavapipe est presque déterministe : tolérances serrées. Régressions connues détectées : `--env DASH_VIDEO_DISCOVERY=0`, `--env DASH_XAM_FIBER_FIX=0`. Références : `<copie principale>/work/banc/refs/2.0.13604.0-xam` ;
  après un changement VOULU : deux `run`, regarder les captures, puis `refs <exécution> --calib <autre>` ; `init` refait l'instantané.
- **Point d'arrêt matériel en écriture, dans le processus** (qui a écrit cette valeur ?) : `perf_event_open` `PERF_TYPE_BREAKPOINT`, `HW_BREAKPOINT_W`, `bp_addr` = adresse HÔTE (base invitée + adresse), `sigtrap = 1`, `remove_on_exec = 1`,
  `inherit = 1`, `inherit_thread = 1`, ouvert sur CHAQUE fil de `/proc/self/task` ; le gestionnaire SIGTRAP ne traite que `si_code == TRAP_PERF` (`backtrace_symbols_fd`) et chaîne les autres. Marche avec `ptrace_scope = 1` et
  `perf_event_paranoid = 2`, sans gdb ; pile dans `out.log`. Code temporaire dans `dashboards/<variante>/src/` (pris par GLOB), à retirer ensuite. A trouvé l'écriture de `XamLoaderGetDvdTrayState` (prototype faux) dans une vtable.
- **Ghidra** : `tools/ghidra/xd_ghidra.py decompile xam <fonction>` ([ghidra.md](ghidra.md)) ; y consigner tout nom établi dans `symbols/2.0.13604.0/`.
- Vérifier chaque résultat visuel par **capture regardée** (Xvfb + lavapipe), jamais par le seul journal. Écrans X dédiés par tâche, `ulimit -c 0`, `XKEYS_HOLD=0.12`.
- Shaders natifs : `DASH_NGPU_SHADERS`, `DASH_HUD_SHADERS` (sinon `<game_data_root>/shaders/{dash,hud}`, générés à l'import) ; 258/258 dash et 34/34 HUD traduits.
  Modules XAM/HUD : `python3 tools/regen_xam_modules.py` après tout changement de manifeste ou d'overrides, puis compilation (il lance déjà `xam_unimpl_patch.py`).
- Builds longs en arrière-plan, attente BORNÉE ; jamais deux builds lourds simultanés ; un seul agent par groupe de fichiers.

## Faits récents

- **Une seule variante Kinect** `dashboards/2.0.13604.0-xam`, XAM recompilé par défaut (l'ancienne variante HLE est supprimée).
- **Fuseau horaire** : XConfig 3/1..7 vient de l'hôte (`TZ` ou `/etc/localtime`, `common/src/host_timezone.h`), rapproché de la table des fuseaux du Dashboard (cherchée dans l'image chargée, `timezone_table.h`). Un nom absent de la table
  (« CET ») faisait réécrire GMT au démarrage. **17559 : noms laissés vides** (`kernel_xconfig.cpp`) : plantage de Clock non expliqué (cause non trouvée), détail dans `git show d96c252:docs/REPRISE.md`.
- **Police** : `dash_font_patch.cpp` ne remplace la police principale (JKLatin) par XenonSCLatin que si `flash/XenonSCLatin.xtt` est importée ; sinon tout le texte disparaissait. Le glyphe Gamerscore U+E00A n'est que dans SCLatin ; `DASH_FONT_PATCH=0` désactive.
- **KeBugCheck fatal** (runtime `7f60045f`) : `[FATAL] *** STOP: 0x<code> ... appelant lr=0x…` puis `abort()` ; `xd_ghidra.py decompile <module> 0x<lr>` donne l'appelant. Le recompilateur termine aussi le bloc après un `bl` vers KeBugCheck.
- **Manettes** (2026-11-27) : une manette virtuelle XInputd par emplacement de l'`InputSystem` (`kernel_xinputd.cpp`) et fusion des autres manettes dans les lectures système de XAM
  (`xam_input_patch.cpp`, `DASH_XAM_INPUT_MERGE=0`) : le Guide, le clavier virtuel et les boîtes ne lisent que le port de leur utilisateur. Bouton Guide SDL activé (`DASH_GUIDE_BUTTON=0`).
  Banc sans matériel : `DASH_TEST_PAD_FIFO=<tube>` (manettes SDL virtuelles, `dash_test_pads.cpp`, syntaxe dans [xam_recompile.md](xam_recompile.md)).
- **Notifications** : XAM recompilé et le Dashboard (HLE) ont deux files ; ce que XAM diffuse et que le Dashboard attend doit être rediffusé (`xam_notify_patch.cpp` : `0x80040016`,
  bibliothèques ouvertes depuis le Guide ; `dash_xam_redirect.cpp` : `XN_SYS_SIGNINCHANGED`, `XN_SYS_PROFILESETTINGCHANGED`). L'inverse (XAM qui attend une notification du HLE) est la piste du toast « signed out ».
- **Clock et résolution** : `XamFormatDateString/TimeString` servis par XAM (vides dans le runtime ; Ghidra les nomme à tort `XInputd*`) ; `VdSetDisplayModeOverride` accepté
  (`kernel_video_output.cpp`) : le Dashboard pose la question de confirmation, le rendu reste en 1280x720.
- **Avatar** : Customize Avatar (`XamLaunchAvatarEditor`) lance l'éditeur complet `AvatarEditor.xex` (titre `584D07D1`, base `0x92000000` comme dash.xex, d'où un second exécutable
  `avatar`, `dashboards/2.0.13604.0-avatar/`, mêmes XAM et HUD recompilés, façade ngpu `avatar13604`). Le Dashboard écrit `<DASH_XAM_STATE>/session.txt` (XUID et données de lancement EPIX,
  `common/src/dash_session.cpp`), l'éditeur reconnecte le compte, Save and Exit (`XamLoaderLaunchTitleEx(NULL)`) rend la main au superviseur qui relance le Dashboard. Sous AppImage :
  AppRun relancé avec `XENONDASH_EXE=avatar`, journal `avatar.log`, shaders `shaders/avatar` générés à l'import. Repli MiniCreator journalisé si `avatar` manque ; `DASH_AVATAR_EXE` (diagnostic).
  Retour : commande `0x35` des données de retour → chaîne My Xbox (`dash_return_channel.cpp`, `DASH_RETURN_CHANNEL=0` désactive).
  Détails : [xam_recompile.md](xam_recompile.md). Après `XamAvatarSetManifest`, manifeste relu et `XN_SYS_PROFILESETTINGCHANGED` rediffusé (avatar à jour dans My Xbox).
- **Paramètres système** : `ExSetXConfigSetting` (catégories 3 à 7) persisté dans `<données>/xconfig.toml` (`kernel_xconfig.cpp`, seulement les valeurs différentes du défaut) ;
  `XamGetLanguage` lit la langue persistée, `XGetLanguage` servi par XAM. Family Settings non vérifié au banc.
- **Terminal** : `[ngpu-diag]` seulement avec `DASH_NGPU_DIAG=1` ; les dessins sans pixel shader à masque couleur nul (passe de profondeur de l'avatar) sont rendus.
- **AppImage Steam Deck** (2026-12-01, `tools/make_appimage.sh 2.0.13604.0-xam`, détail dans [technique.md](technique.md) « Steam Deck ») : accès Kinect sans règle udev
  (ACL temporaire, `XENONDASH_KINECT_ACCESS`, `--install-udev`), glibc abaissée (`glibc_compat.py`), libstdc++ de compatibilité, toolchain + sysroot pour recompiler un jeu,
  mode titre (XAM recompilé) sans variable manuelle. **Vérifié ici** : tests `test_kinect_access.py` (nœuds factices), extract-and-run 60 s sous Xvfb + lavapipe
  (Welcome affiché, capteur factice inaccessible → Dashboard sans capteur), construction complète de Kinect Adventures! depuis l'AppImage extraite avec `/usr/include`
  masqué (sysroot, lld), exigences de versions contrôlées contre les paquets de SteamOS 3.9. **À vérifier sur le Deck** : ACL réelle via pkexec sous KDE (compte `deck`
  sans mot de passe), Mode Jeu/Gamescope, RADV, durée et place d'une recompilation, capteur réel avec Kinect Adventures!.
- **Fibres de XAM** (`src_xam_patch/xam_fiber_switch.cpp`) : `sub_819BF2E0` bascule vraiment de pile (ucontext) ; sans cela un fil tourne à 99 % d'un cœur ; `DASH_XAM_FIBER_FIX=0` désactive.

## Pièges

- **« Enter pass code »** : `signin.xex` compare `RtlCompareMemoryUlong` à 4 ; une `librexruntime.so` sans le correctif `7151265f` renvoie 1. Le binaire a `RUNPATH=$ORIGIN` : la copie voisine (posée par `xd_runtime_beside` à chaque édition de liens)
  est celle du runtime courant ; un `LD_LIBRARY_PATH` vers une autre copie l'emporte sur elle.
- **Stubs du runtime qui n'écrivent pas leurs sorties** (`REX_EXPORT_STUB` laisse r3, souvent le pointeur de sortie = « succès » ; l'appelant lit des résidus de pile) : écran qui varie d'un build à l'autre ; chercher d'abord les `STUB` du
  journal. Sans argument, r3 garde `this` (< 0x80000000), lu comme HRESULT de succès (`XamIsIptvEnabled`). Un prototype FAUX est pire (`XamLoaderGetDvdTrayState` écrivait dans l'objet de l'appelant). Cas : liste des résolutions
  (`kernel_video_output.cpp`).
- **Touches** : le mappage est celui du Dashboard (`common/src/dash_input.h`) : `Entrée` = A, `P` = Start, `Tab` = Back. Avant de conclure à un gel, vérifier qu'une autre touche change l'image.
- **Journaux** : `dash.log` n'est pas stdout (`[ngpu]` va sur stderr ; lire les deux, `> run.out 2>&1`). Demander le FICHIER `~/.local/share/xenondash/2.0.13604.0-xam/dash.log` à l'utilisateur, pas un collage de console.
  `DASH_GUIDE_TRACE=1` (ouverture du Guide), `DASH_LOGON_TRACE=1` (tâche de connexion `sub_818B2BF8`), `DASH_HUD_RESOLVES=1` (formes de Resolve du HUD).
- Tas invités 0x8… et 0x9… : deux vues du même fichier (`REX_ALIAS_XEX_HEAPS=1` rétablit l'ancien mode) ; une `function_table_base` par module, sans recouvrement en adresses PHYSIQUES.
- **`banc.py start --data D` ne copie pas D** : il le modifie. Toujours passer une copie de `work/banc/refs/2.0.13604.0-xam/donnees` (un agent a abîmé l'instantané le 2026-11-26, restauré).
- **Journal du Deck** : `dash.log` s'accumule d'un lancement à l'autre ; ne garder que les sessions à partir du dernier `dash starting` utile. L'utilisateur peut le supprimer entre deux séries de tests.
- **Pas de `pgrep -f`/`pkill -f`** (ils se retrouvent eux-mêmes) : `pkill -9 -x dash` ou PID, toute attente `while pgrep` bornée. Plusieurs instances de dash : touches vers la mauvaise fenêtre et OOM (~2 Go d'arène chacune) ;
  `pgrep -c -x dash` avant d'interagir.
- `tools/dash_shaders.py` attend `xxhsum` ≤ 0.8.1. Les instrumentations dans `dashboards/*/generated/**` sont perdues à la régénération : sondes temporaires seulement, le correctif durable va dans `common/src`, `native_gpu` ou `runtime/`.
- **Runtime** (`runtime/`) : une modification est reconstruite automatiquement (configure suivant d'un Dashboard, `recipe_build.py`, `regen_xam_modules.py`,
  `make_appimage.sh`) ; `python3 tools/runtime.py status` dit si `out/runtime` est à jour, `ensure --force` force. Dans un worktree neuf : `git submodule update --init
  --recursive` (sous-modules de `runtime/thirdparty`), puis les `assets/` du Dashboard (copies ou liens physiques : le codegen refuse un lien symbolique vers l'extérieur).
  Un changement de commit d'un sous-module de `runtime/thirdparty` est vu par `runtime.py` (empreinte), pas par les dépendances du configure : `tools/runtime.py ensure`.
  Tests du runtime : `python3 tools/runtime.py test` (arbre `out/runtime/tests`) ; au 1er/12, 1700 sur 1707 passent, 7 échecs antérieurs à la fusion
  (calendrier `chrono_test`, `OpenExisting`, `Depfile`, `vrsqrtefp128`).

## Suite

Voir la section **To-Do** de [PLAN.md](../PLAN.md), seule liste du projet.

### Prochaine session : le suivi de squelette (Kinect) ne produit aucun joueur

État au 2026-12-01 au soir, après trois essais sur le Steam Deck avec le vrai capteur (AppImage `out/appimage/XenonDash-Kinect.AppImage`, à reconstruire par
`tools/make_appimage.sh 2.0.13604.0-xam` : le Dashboard doit d'abord être compilé, ses assets importés sont dans la copie principale ou un worktree qui les a) :
- Corrigés : écran noir/rendu RADV (présentation Vulkan à attente bornée), gel après la connexion (`XamIsUIActive` : export de XAM), Kinect Tuner des réglages
  (redirigé vers XAM), construction de jeux sur SteamOS (libstdc++ embarquée héritée par `rexglue`/XenosRecomp, `XD_COMPAT_LIBS`). Journal complet par lancement :
  `~/.local/share/xenondash/logs/`, rapport `--diag`.
- **Non résolu** : la vue Kinect (cadre en bas à droite) reste noire ; dans Kinect Tuner > Hand Tracking, la vue profondeur verte, la silhouette blanche et
  les mains violettes n'apparaissent pas. Journal `[nui] trame de squelettes` : « 0 suivi(s) » pendant 2 min, alors que profondeur et couleur arrivent aux rappels
  de `dashnui` à 30/s sans perte. Donc le suivi invité (`dashnui.xex`) ne produit aucun squelette ; ce n'est pas (seulement) un défaut d'affichage. Il n'est pas
  établi que le joueur était dans le champ (2,5 à 3 m, corps entier) pendant ces trames.
- Pistes, non prouvées : requêtes caméra `PsCam` 25, 33, 35, 36 répondues « inconnu : succès sans données » (`kernel_kinect.cpp`) ; paquet capteur
  `NATALDEVICEPACKAGE` synthétique (versions 0, `audios.bin` vide) ; données d'étalonnage de la profondeur ; fichiers de modèle du suivi chargés par
  `XamContentOpenFile` (ordinal 617, lr `0x921772AC`) ; format ou échelle des images de profondeur remises aux rappels.
- **Enquête à mener** : (1) lister ce que `dashnui.xex` et XAM demandent au capteur avant de produire un squelette (`DASH_KINECT_TRACE=1`, journaux `[kinect]`,
  décompilation Ghidra de `dashnui.xex`, voir [ghidra.md](ghidra.md)) ; (2) comparer avec l'enregistrement de référence `rec2`/`rec4` (DASH_KINECT_REPLAY) : le
  suivi a-t-il déjà produit un joueur en rejeu ? ; (3) identifier la source des données manquantes (réponses PsCam réelles par capture USB, paquet
  capteur du Dashboard 13604 d'origine) ; (4) corriger de façon fidèle, sans simuler de squelette. Test final : debout à 2,5 à 3 m, bras écartés, puis
  `--diag` avec la ligne `[nui] trame de squelettes`.
- **Hors de portée tant que l'audio n'est pas fourni** : la commande vocale « Xbox » (voir [kinect.md](kinect.md)).
- À décider par l'utilisateur : `dashboards/2.0.13604.0-avatar/generated/` (95 fichiers de code Microsoft traduit, versionnés depuis `148eea1`, contraire à la
  règle du dépôt) ; archivage du dépôt forge `xenondash-sdk`.

### Organisation du dépôt

Une seule branche `main` (= `origin/main`), aucune étiquette, aucun worktree permanent. Pour un travail isolé : worktree et branche temporaires, fast-forward sur
`main`, poussée, puis suppression de la branche et du worktree. `.claude/` n'est pas versionné. Les données de l'utilisateur (`work/`, `firmware/`, jeux dans
`~/XenonDash`) ne sont jamais dans le dépôt. Un build neuf du Dashboard exige les assets importés (`dashboards/2.0.13604.0-xam/assets/…`, par l'import au premier
lancement) : sans eux la génération de code échoue (« DLL XEX not found: …Guide.AvatarMiniCreator.xex »).
