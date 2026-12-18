# Bench, diagnostics, pitfalls

## Method

- Cause proven before code (gdb batch, watchpoints on memory aliases, `--log_flush_interval=1`, `RT_HOOK_RAW`); refuted hypothesis removed. PPC `tools/re/ppc_dis.py`, D3D `tools/d3d_match.py`.
- **`tools/banc.py`** `start keys shot wait cpu grep stop`: like AppImage, copies library (`XENONDASH_LIBRARY_DIR`, else scan rewrites `~/.local/share/xenondash/library`), Xvfb without pointer, stop by PID. Other version: `--build … --unset DASH_XAM_MODULE --unset DASH_PROFILE_MODE`. `--appimage`. ⚠ `--data D` MODIFIES D. `cpu`: exclude `llvmpipe-*`. Crash: `--gdb` (stack, instruction, registers → `out.log`), `--gdb-pre F`, `--gdb-x F`.
- **`tools/banc_suite.py`** (`xd test --suite`/`--tout`; screen = failures + 1 contact sheet `<nom>_planche.png`, full output `out/xd/banc-*.log`). Scenarios `PARCOURS`: `premiere` (factory console, no sensor: `dash.firstuse` 11× A → XAM relaunch → hub; keeps state `configuree`), `menus` (Welcome … signed-in Guide, `DASH_KINECT=0`), `squelette` (replay `rec6`: player tracked ≥ 90 %, wave → Kinect Hub). All: dash alive, no `*** STOP`/`[fibre]`, 0 `[error]` outside allowed, CPU/thread; snapshot shader stamps = `SHADER_VERSION`. Control regressions `--env DASH_VIDEO_DISCOVERY=0`, `DASH_XAM_FIBER_FIX=0`.
- Step words: `Return`, `Right*5`, `~8` pause, `@nom` capture, `?regex@120` wait (no spaces). Manual: `xd banc essai n` → `xd banc joue n Down Return @a` (1 call, 1 sheet) → `xd banc fin n`.
- States: `base` = snapshot `donnees`; `neuve` = w/o `xconfig.toml`/profiles/`Content`; saved `<refs>/etats/<nom>` (settings + profiles + content, shaders from `donnees`). ⚠ `configuree` = pad-only console: w/ sensor `dash.firstuse` restarts (`nui`/`vui` bits absent) → Kinect scenarios start from `base`.
- Refs `<copie principale>/work/banc/refs/2.0.13604.0` (`menus`), `…/parcours/<nom>` (others); intended change: 2 `run` (`--name`), look at sheets, `xd banc refs <exec> --calib <autre>`; `init` redoes snapshot; `xd banc shaders` regenerates its shaders (old: `shaders.precedent`).
- **In-process watchpoint** (who writes?): `perf_event_open` `PERF_TYPE_BREAKPOINT`, `HW_BREAKPOINT_W`, `bp_addr`=host, `sigtrap=1 remove_on_exec=1 inherit=1 inherit_thread=1`, on each `/proc/self/task`; SIGTRAP `si_code==TRAP_PERF` → `backtrace_symbols_fd`, chain. OK with `ptrace_scope=1 perf_event_paranoid=2`. Temp code `dashboards/<v>/src/` (GLOB), remove after.
- Visual = capture looked at. One X screen per task, `ulimit -c 0`, `XKEYS_HOLD=0.12` (0.8 if input slow; presses ignored during animations).
- Shaders: `DASH_NGPU_SHADERS`/`DASH_HUD_SHADERS`; 258/258 dash (bench), 34/34 HUD (2/12).
- Docs ↔ code: `tools/tests/test_docs.py` (cited paths and variables, code references to a doc section or palier); renaming a cited section = test breaks.
- Manifest/overrides changed → `regen_xam_modules.py` then build.
- Long builds in background, bounded wait, 1 at a time, 1 agent per file group.

## Manual bench (host/container)

`Xvfb :N -screen 0 1280x720x24 -fbdir d` (`d` and `/tmp/.X11-unix` 1777); capture `tools/xwd2png.py d/Xvfb_screen0 o.png`; `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json`, `MESA_VK_WSI_PRESENT_MODE=immediate` (`DASH_ENV`) else black. ✗ real GPU on Xvfb (DRI3); `:0` capture black. Focus: `xdotool windowfocus $(xdotool search --onlyvisible . | tail -1)`.
`DISPLAY=:N DASH_AUDIO=nop VK_ICD_FILENAMES=… dash --game_data_root=~/.local/share/xenondash/2.0.13604.0`; wait 60 s; expected: XMB.
Real games: mount (`XENONDASH_GAMES_DIR`); synthetic entry without files → memset crash at 1st present.
Memory/CPU profile (15/12; `perf` ✗ `perf_event_paranoid=2`, `ptrace` ✗ scope 1, no root): heap = `LD_PRELOAD=/usr/lib/libtcmalloc_and_profiler.so.4 HEAPPROFILE=d/h HEAP_PROFILE_INUSE_INTERVAL=10000000`, `.heap` text (stack addresses + `MAPPED_LIBRARIES`) → `addr2line` (no `pprof`); CPU = `LD_PRELOAD` shim with `setitimer(ITIMER_PROF)` + `backtrace()` in a `SIGPROF` handler. Lavapipe numbers ✗ (llvmpipe threads, libLLVM 91 MB, Vulkan 78 MB): measure with `tools/xd radv`. `DASH_NGPU_DIAG=1`: `present_ms`/`conversion_ms` per 600 frames.
RADV 15/12 (Dashboard 13604 at rest): RSS 494 → 350 MB (✓ `XmaContext::Setup` allocated 320 × ~450 KB FFmpeg contexts, freed at 1st `PrepareDecoder`: now lazy + freed in `Release`; live heap 216 → 33 MB). 1 guest thread ≈ 25 % core; present = `conversion_ms` 1.5 (dominated by memcpy into uncached staging, SSE2 loop ✗ no gain, measured) + `queuepresent_ms` 12.5 (FIFO wait, not CPU). ? XMA real decode after lazy context not run (bench `DASH_AUDIO=nop`).
XMA change 15/12 verified: FNV hash of each decoded frame (ctx 0-2, 301 frames) bit-identical old/new runtime. ⚠ final mix not comparable run to run when startup speed changes (UI sounds fire at other times): compare decoder frames, not `audio.wav`. Audio headless: SDL has only alsa/pulseaudio/pipewire (no `dummy`/`disk`); ALSA `file`+`null` plugin runs unpaced (3.4 GB in 60 s ✗); use `radv --audio`.
gdb: `handle SIGSEGV nostop noprint pass` mandatory (else false `[rec2]` crashes). RADV+Wayland headless: `tools/xd radv` (`tools/radv.py`; manual recipe: `technique.md`).

## ⚠ Pitfalls

- Runtime codegen modified: `xd build` regenerates (`generated/codegen.runtime`); ✗ raw `cmake --build`. Runtime reinstalled: PCH `out/build/*/CMakeFiles/dash_recomp.dir/cmake_pch.hxx.pch` stale ("has been modified since the precompiled header") → delete it.
- Codegen (`runtime`, e.g. `dash.firstuse.xex`): N× `BaseHeap::Release failed because address is not a region start` at exit = harmless (`XexModule::Unload` `xex_module.cpp`, after generation; summary « 0 written, N unchanged » OK). ? teardown order (heap page table cleared before module unload), unmeasured.
- Kinect preview (Hub, bottom-right box): renders under lavapipe w/ v5 snapshot shaders (replay `rec6`, 14/12); black measured 10/12 = stale shaders. Deck black box (bisected 10/12 w/ per-commit AppImages `XenonDash-Kinect-<commit>.AppImage`, data link `2.0.13604.0-xam` → `2.0.13604.0`). Cause 10/12: AppImage shipped a stale `xenosrecomp/build/XenosRecomp/XenosRecomp` (make_appimage copied it w/o rebuild) → Deck regenerated 80/288 `dash` SPIR-V different (incl. `CE950F3EB8C7788D`, Kinect box passes); fix: make_appimage runs `build_xenosrecomp.sh`. Check: generate `dash` w/ AppImage's XenosRecomp (`--appimage-extract usr/share/xenondash/*`) vs source build, `diff -rq`. `[nui] cadence … trames nouvelles/s` = changes of the 6 skeleton slots seen by dash (`dash_xam_redirect.cpp`), 0 = no player detected, ✗ engine stall; sensor flow = `[kinect] images remises aux rappels de dashnui`.
- Stale snapshot shaders: dashnui PS `5DA98975` → every pixel invalid (`1E7B0000` = 0x1770, depth `1D780000` = 0) → tracking 0 %, Tuner image empty, Hub preview black (measured 11/12, stamp v1). Suite fails on stamp ≠ `SHADER_VERSION` → `xd banc shaders` (fresh: 255200 non-zero words at `1D780000`, tracking 28-96 %).
- "Enter pass code": signin expects `RtlCompareMemoryUlong`=4; runtime without `d787e8fe` returns 1. `RUNPATH=$ORIGIN`, but `LD_LIBRARY_PATH` wins.
- `RT_EXPORT_STUB`: r3 (often output ptr) = "success", outputs unwritten → screen varies between builds; search `STUB`. No arg: r3=`this`<80000000 = HRESULT OK (`XamIsIptvEnabled`). Wrong prototype worse (`XamLoaderGetDvdTrayState`). Case: resolution list (`kernel_video_output.cpp`).
- Keys (`common/src/dash_input.h`): Enter=A, P=Start, Tab=Back.
- `dash.log` ≠ stdout (`[ngpu]` stderr; `> run.out 2>&1`), truncated without flush, cumulative (since last `dash starting`). Ask for file `~/.local/share/xenondash/2.0.13604.0/dash.log` (AppImage: `logs/`). Traces `DASH_GUIDE_TRACE`, `DASH_LOGON_TRACE` (`818B2BF8`), `DASH_HUD_RESOLVES`.
- Heaps `8…`/`9…` = 2 views (`RT_ALIAS_XEX_HEAPS=1`); `function_table_base` without physical overlap.
- `--data`: copy of `work/banc/refs/2.0.13604.0/donnees` mandatory (snapshot damaged 26/11).
- `banc.py` sets `DASH_FIRSTUSE=0` (snapshots have no first-use settings); `premiere` sets 1. After a relaunch the new dash has another PID (`banc_suite.vivant`, `banc.py stop` handles it). A stored 7/`0x000C` wins over `DASH_FIRSTUSE=0`.
- ✗ `pgrep -f`/`pkill -f`; `pkill -9 -x dash`/PID; `pgrep -c -x dash` before interacting; bounded waits.
- `dash_shaders.py`: `xxhsum`≤0.8.1.
- `generated/**`: temp probes only.
- Runtime: `runtime.py status` / `ensure --force`.
- gdb: `break *__imp__sub_X`; `ctx.r3` = `*(unsigned*)$rdi`; in batch, `commands…continue` stops gdb silently → `gdb.Breakpoint.stop()` returning False; `gdb -p` requires `LD_PRELOAD=libptracer.so`.
- gdb on XUI modules (signin…): `*__imp__sub_X` in `--gdb-pre` file fails before `.so` loads → create breakpoints from `gdb.events.new_objfile`; breakpoint on XAM send `8197F6E8` enabled only inside studied function (`FinishBreakpoint`), else far too slow.

AppImage under RADV (18/12): `tools/xd radv --appimage [f]` (`tools/radv_appimage.py`) = AppImage `--no-fullscreen --checklist` under weston headless, HOME + copy of `~/.local/share/xenondash/<v>` temporary, 6 checks on session log (args kept, `--checklist` line, `logs/records/*`, alive, no crash); `--args="…"`, `--env K=V`, `-v`; log → `work/radv_appimage.log`, PNG `work/radv_appimage.png`. ⚠ 18/12 build `4f8bb63f`: checks ✓ but capture WHITE (log `100 % de pixels non noirs`), also without `--checklist`, with `DASH_FIRSTUSE=0 XKEYS_HOLD=0.12`, and with banc ref data; direct `dash` (`xd radv`) renders Hub → AppImage path (AppRun env, `native` shaders regenerated at 1st launch ~25 s) ? cause unmeasured.
