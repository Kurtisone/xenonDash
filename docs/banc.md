# Banc, méthode de mesure et outils de diagnostic

Banc visuel (`banc.py`, `banc_suite.py`), points d'arrêt matériels, Ghidra, pièges complets du chantier.
À lire avant de tester ou de diagnostiquer un plantage.
Commandes courtes : `tools/xd run`, `tools/xd test --suite`, `tools/xd log`.

Sommaire : Méthode ; Pièges.

Comment tester et diagnostiquer le Dashboard sans le Deck : banc visuel (`tools/banc.py`, `banc_suite.py`), points d'arrêt, Ghidra, shaders.
Commandes courantes : `tools/xd` (voir CLAUDE.md). Build : [compilation.md](compilation.md).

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

## Pièges (complets)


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
