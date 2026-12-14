# Bench, diagnostics, pitfalls

## Method

- Cause proven before code (gdb batch, watchpoints on memory aliases, `--log_flush_interval=1`, `REX_HOOK_RAW`); refuted hypothesis removed. PPC `tools/re/ppc_dis.py`, D3D `tools/d3d_match.py`.
- **`tools/banc.py`** `start keys shot wait cpu grep stop`: like AppImage, copies library (`XENONDASH_LIBRARY_DIR`, else scan rewrites `~/.local/share/xenondash/library`), Xvfb without pointer, stop by PID. Other version: `--build … --unset DASH_XAM_MODULE --unset DASH_PROFILE_MODE`. `--appimage`. ⚠ `--data D` MODIFIES D. `cpu`: exclude `llvmpipe-*`. Crash: `--gdb` (stack, instruction, registers → `out.log`), `--gdb-pre F`, `--gdb-x F`.
- **`tools/banc_suite.py run`** (~4 min, rc 0/1): Welcome, My Xbox, Game/Video Library, Console Settings, Screen Resolution, Guide, Sign In, signed-in Guide; captures vs refs; log without `*** STOP`/`[fibre]`, display discovery present, 0 `[error]` outside `ERROR_ALLOWED` (empty); CPU/thread after Guide. Control regressions `--env DASH_VIDEO_DISCOVERY=0`, `DASH_XAM_FIBER_FIX=0`. Refs `<copie principale>/work/banc/refs/2.0.13604.0`; intended change: 2 `run`, look, `refs <exec> --calib <autre>`; `init` redoes snapshot.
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
gdb: `handle SIGSEGV nostop noprint pass` mandatory (else false `[rec2]` crashes). RADV+Wayland headless: `technique.md`.

## ⚠ Pitfalls

- Runtime codegen modified (`runtime/src/codegen/`): `xd build` doesn't regenerate → `rm dashboards/2.0.13604.0/generated/inputs.sha256`. Runtime reinstalled: PCH `out/build/*/CMakeFiles/dash_recomp.dir/cmake_pch.hxx.pch` stale ("has been modified since the precompiled header") → delete it.
- Codegen (`rexglue`, e.g. `dash.firstuse.xex`): N× `BaseHeap::Release failed because address is not a region start` at exit = harmless (`XexModule::Unload` `xex_module.cpp`, after generation; summary « 0 written, N unchanged » OK). ? teardown order (heap page table cleared before module unload), unmeasured.
- Kinect preview (Hub, bottom-right box) always black under lavapipe, even on `32aa4cfa` (Deck 5/12: tracking 100 %), replay `rec5`/`rec6` (measured 10/12) ⇒ bench can't bisect it: Deck only (bisected 10/12 w/ per-commit AppImages `XenonDash-Kinect-<commit>.AppImage`, data link `2.0.13604.0-xam` → `2.0.13604.0`). Cause 10/12: AppImage shipped a stale `xenosrecomp/build/XenosRecomp/XenosRecomp` (make_appimage copied it w/o rebuild) → Deck regenerated 80/288 `dash` SPIR-V different (incl. `CE950F3EB8C7788D`, Kinect box passes); fix: make_appimage runs `build_xenosrecomp.sh`. Check: generate `dash` w/ AppImage's XenosRecomp (`--appimage-extract usr/share/xenondash/*`) vs source build, `diff -rq`. `[nui] cadence … trames nouvelles/s` = changes of the 6 skeleton slots seen by dash (`dash_xam_redirect.cpp`), 0 = no player detected, ✗ engine stall; sensor flow = `[kinect] images remises aux rappels de dashnui`.
- Snapshot shaders (`work/banc/refs/2.0.13604.0/donnees/shaders`) don't follow `SHADER_VERSION` (✗ check): stale dashnui PS `5DA98975` → every pixel invalid (`1E7B0000` = 0x1770, depth `1D780000` = 0) → tracking 0 %, Tuner image empty (measured 11/12, stamp v1); ? also the black Kinect box above. Regenerated v5 14/12 (old: `shaders-v1.bak`). Check `*.stamp`; regenerate on a copy, from main checkout (`xexinfo` built there): `PYTHONPATH=tools python3 tools/appimage/xenondash_import.py <copie> --regen-shaders` (fresh: 255200 non-zero words at `1D780000`, tracking 28-96 %).
- "Enter pass code": signin expects `RtlCompareMemoryUlong`=4; runtime without `d787e8fe` returns 1. `RUNPATH=$ORIGIN`, but `LD_LIBRARY_PATH` wins.
- `REX_EXPORT_STUB`: r3 (often output ptr) = "success", outputs unwritten → screen varies between builds; search `STUB`. No arg: r3=`this`<80000000 = HRESULT OK (`XamIsIptvEnabled`). Wrong prototype worse (`XamLoaderGetDvdTrayState`). Case: resolution list (`kernel_video_output.cpp`).
- Keys (`common/src/dash_input.h`): Enter=A, P=Start, Tab=Back.
- `dash.log` ≠ stdout (`[ngpu]` stderr; `> run.out 2>&1`), truncated without flush, cumulative (since last `dash starting`). Ask for file `~/.local/share/xenondash/2.0.13604.0/dash.log` (AppImage: `logs/`). Traces `DASH_GUIDE_TRACE`, `DASH_LOGON_TRACE` (`818B2BF8`), `DASH_HUD_RESOLVES`.
- Heaps `8…`/`9…` = 2 views (`REX_ALIAS_XEX_HEAPS=1`); `function_table_base` without physical overlap.
- `--data`: copy of `work/banc/refs/2.0.13604.0/donnees` mandatory (snapshot damaged 26/11).
- `banc.py` sets `DASH_FIRSTUSE=0` (snapshots have no first-use settings); test it w/ `--env DASH_FIRSTUSE=1`. After a relaunch the new dash is untracked: stop it by PID.
- ✗ `pgrep -f`/`pkill -f`; `pkill -9 -x dash`/PID; `pgrep -c -x dash` before interacting; bounded waits.
- `dash_shaders.py`: `xxhsum`≤0.8.1.
- `generated/**`: temp probes only.
- Runtime: `runtime.py status` / `ensure --force`.
- gdb: `break *__imp__sub_X`; `ctx.r3` = `*(unsigned*)$rdi`; in batch, `commands…continue` stops gdb silently → `gdb.Breakpoint.stop()` returning False; `gdb -p` requires `LD_PRELOAD=libptracer.so`.
- gdb on XUI modules (signin…): `*__imp__sub_X` in `--gdb-pre` file fails before `.so` loads → create breakpoints from `gdb.events.new_objfile`; breakpoint on XAM send `8197F6E8` enabled only inside studied function (`FinishBreakpoint`), else far too slow.
