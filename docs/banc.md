# Banc, diagnostic, pièges

## Méthode

- Cause prouvée avant code (gdb batch, watchpoints sur alias mémoire, `--log_flush_interval=1`, `REX_HOOK_RAW`) ; hypothèse réfutée retirée. PPC `tools/re/ppc_dis.py`, D3D `tools/d3d_match.py`.
- **`tools/banc.py`** `start keys shot wait cpu grep stop` : comme l'AppImage, copie bibliothèque (`XENONDASH_LIBRARY_DIR`, sinon scan réécrit `~/.local/share/xenondash/library`), Xvfb sans pointeur, arrêt par PID. Autre version : `--build … --unset DASH_XAM_MODULE --unset DASH_PROFILE_MODE`. `--appimage`. ⚠ `--data D` MODIFIE D. `cpu` : écarter `llvmpipe-*`. Plantage : `--gdb` (pile, instruction, registres → `out.log`), `--gdb-pre F`, `--gdb-x F`.
- **`tools/banc_suite.py run`** (~4 min, rc 0/1) : Welcome, My Xbox, Game/Video Library, Console Settings, Screen Resolution, Guide, Sign In, Guide connecté ; captures vs réfs ; log sans `*** STOP`/`[fibre]`, découverte affichage présente, 0 `[error]` hors `ERROR_ALLOWED` (vide) ; CPU/fil après Guide. Régressions témoins `--env DASH_VIDEO_DISCOVERY=0`, `DASH_XAM_FIBER_FIX=0`. Réfs `<copie principale>/work/banc/refs/2.0.13604.0` ; changement voulu : 2 `run`, regarder, `refs <exec> --calib <autre>` ; `init` refait l'instantané.
- **Watchpoint in-process** (qui écrit ?) : `perf_event_open` `PERF_TYPE_BREAKPOINT`, `HW_BREAKPOINT_W`, `bp_addr`=hôte, `sigtrap=1 remove_on_exec=1 inherit=1 inherit_thread=1`, sur chaque `/proc/self/task` ; SIGTRAP `si_code==TRAP_PERF` → `backtrace_symbols_fd`, chaîner. OK avec `ptrace_scope=1 perf_event_paranoid=2`. Code temporaire `dashboards/<v>/src/` (GLOB), à retirer.
- Visuel = capture regardée. Écran X par tâche, `ulimit -c 0`, `XKEYS_HOLD=0.12` (0.8 si entrées lentes ; appuis ignorés pendant animations).
- Shaders : `DASH_NGPU_SHADERS`/`DASH_HUD_SHADERS` ; 258/258 dash (banc), 34/34 HUD (2/12).
- Docs ↔ code : `tools/tests/test_docs.py` (chemins et variables cités, renvois du code vers une section ou un palier des docs) ; renommer une section citée = le test casse.
- Manifeste/overrides changés → `regen_xam_modules.py` puis build.
- Builds longs en fond, attente bornée, 1 à la fois, 1 agent par groupe de fichiers.

## Banc manuel (hôte/conteneur)

`Xvfb :N -screen 0 1280x720x24 -fbdir d` (`d` et `/tmp/.X11-unix` 1777) ; capture `tools/xwd2png.py d/Xvfb_screen0 o.png` ; `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json`, `MESA_VK_WSI_PRESENT_MODE=immediate` (`DASH_ENV`) sinon noir. ✗ GPU réel sur Xvfb (DRI3) ; capture `:0` noire. Focus : `xdotool windowfocus $(xdotool search --onlyvisible . | tail -1)`.
`DISPLAY=:N DASH_AUDIO=nop VK_ICD_FILENAMES=… dash --game_data_root=~/.local/share/xenondash/2.0.13604.0` ; attendre 60 s ; attendu : XMB.
Jeux réels : monter (`XENONDASH_GAMES_DIR`) ; entrée synthétique sans fichiers → crash memset au 1er present.
gdb : `handle SIGSEGV nostop noprint pass` obligatoire (sinon faux plantages `[rec2]`). RADV+Wayland headless : `technique.md`.

## ⚠ Pièges

- Codegen runtime modifié (`runtime/src/codegen/`) : `xd build` ne régénère pas → `rm dashboards/2.0.13604.0/generated/inputs.sha256`. Runtime réinstallé : PCH `out/build/*/CMakeFiles/dash_recomp.dir/cmake_pch.hxx.pch` périmé (« has been modified since the precompiled header ») → le supprimer.
- « Enter pass code » : signin attend `RtlCompareMemoryUlong`=4 ; runtime sans `d787e8fe` rend 1. `RUNPATH=$ORIGIN`, mais `LD_LIBRARY_PATH` l'emporte.
- `REX_EXPORT_STUB` : r3 (souvent ptr de sortie) = « succès », sorties non écrites → écran variable entre builds ; chercher `STUB`. Sans arg, r3=`this`<80000000 = HRESULT OK (`XamIsIptvEnabled`). Prototype faux pire (`XamLoaderGetDvdTrayState`). Cas : liste résolutions (`kernel_video_output.cpp`).
- Touches (`common/src/dash_input.h`) : Entrée=A, P=Start, Tab=Back.
- `dash.log` ≠ stdout (`[ngpu]` stderr ; `> run.out 2>&1`), tronqué sans flush, cumulatif (depuis dernier `dash starting`). Demander le fichier `~/.local/share/xenondash/2.0.13604.0/dash.log` (AppImage : `logs/`). Traces `DASH_GUIDE_TRACE`, `DASH_LOGON_TRACE` (`818B2BF8`), `DASH_HUD_RESOLVES`.
- Tas `8…`/`9…` = 2 vues (`REX_ALIAS_XEX_HEAPS=1`) ; `function_table_base` sans recouvrement physique.
- `--data` : copie de `work/banc/refs/2.0.13604.0/donnees` obligatoire (instantané abîmé 26/11).
- ✗ `pgrep -f`/`pkill -f` ; `pkill -9 -x dash`/PID ; `pgrep -c -x dash` avant d'interagir ; attentes bornées.
- `dash_shaders.py` : `xxhsum`≤0.8.1.
- `generated/**` : sondes temporaires seulement.
- Runtime : `runtime.py status` / `ensure --force`.
- gdb : `break *__imp__sub_X` ; `ctx.r3` = `*(unsigned*)$rdi` ; en batch, `commands…continue` arrête gdb sans message → `gdb.Breakpoint.stop()` qui rend False ; `gdb -p` exige `LD_PRELOAD=libptracer.so`.
