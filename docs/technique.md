# Technical: tree, build, kernel, AppImage, Deck, versions

Static recompilation: `runtime/` (independent fork of ReXGlue ← Xenia: codegen `runtime`, `libruntime`) + XenonRecomp. Nothing MS in repo: supplied/regenerated locally.

## Tree

| path | content |
|---|---|
| `common/` | OBJECT lib `xenondash_common` (required: `RT_HOOK(__imp__…)` linked): `DashAppBase` (flash, `OnPre/PostSetup`), profile, GPD/achievements, content, input, mute audio, launcher, XAM redirection, kernel stubs |
| `dashboards/<v>/` | Runtime project: manifest, `overrides.toml` (generated, ✗ edit), `dash_overrides.toml` (manual), 13604/17559: `overrides/<module>_{,auto_}overrides.toml` per XAM/XUI module, `src/` (all `*.cpp` compiled), scripts |
| `ngpu_core/` | generic Vulkan render core (Skate1Native takeover on plume `third_party/plume`): textures, untiling, formats, EDRAM, resolves, pipelines, shaders by microcode key; ✗ runtime/game dependency; `ngpu_core/profiles/skate1` = reference front, `ngpu_core/tools/replay` = offline replay → `ngpu_core.md` |
| `native_gpu/` | OBJECT lib `xenondash_native_gpu` (depends on `runtime::runtime`, links `ngpu_core`): guest D3D facades per version (`NGPU_PROFILE` 6770/13604/avatar13604 → `profiles/*.h` + `src/*_entries.inc`), hooks `d3d_trace.cpp`, null GPU + callback relay `null_gpu.cpp`, XAM HUD `hud_front.cpp`, SDL window + Vulkan `vk_backend.cpp`; also compiled by `tools/templates/game/`; `NGPU_CORE=OFF` (6770) = old render `hooks_draw.cpp`, oracle |
| `games/<TitleID>/` | recipes; `games.example.toml` |
| `runtime/` | ex-`xenondash-sdk`: `src/`, `include/runtime/`, `resources/templates/`, `thirdparty/` (submodules FFmpeg, SDL, fmt…; copied sources libmspack, o1heap, utfcpp: `thirdparty/VENDORED.md`) |
| `media/` | `xdmedia.{h,c}` + submodule `ffmpeg/` (upstream, ~110 MB) → `libxdmedia.so` (host media player, `xam_services.md` « Media »; `tools/media_build.py`) |
| `tools/` | flat chain: `xd`, `runtime.py`, codegen (`codegen_*`, `regen_xam_modules.py`, `gen_*_imports.py`, `port_dashboard.*`), bench (`banc*.py`, `framecmp.py`, `xkeys.py`, `*2png.py`), AppImage (`make_appimage.sh`, `appimage/`, `container/`), games (`recipe_build.py`, `game_library.py`), embedded formats (`stfs`, `xex_*`, `xzp_alias`, `xcontainer`); `tools/re/` = one-off analyses (disassembly, call graph, coverage, inventory, NAND, XZP, SPA); `tools/tests/`, `tools/templates/`, `tools/ghidra/`, `tools/kinect/`, `tools/splash/` (launch screen), `tools/d3d_signatures/` |
| `cmake/xenondash_runtime.cmake`, `tools/runtime.py` | auto runtime build → `out/runtime/` |
| `xenosrecomp/` | shader translator (integrated sources, `ORIGIN.md`) |
| `firmware/<v>/`, `firmware/xebuild-<n>/`, `work/` | unversioned |
| `symbols/2.0.13604.0/` | RE names |

Shared: `common/`, render, `tools/templates/dashboard/`. Per version: manifest, bounds, D3D profiles, `src/` (6770 only: `version_stubs.cpp`, `diag_hooks.cpp`; 17559: `auto_stubs.cpp`). Dashboard ↔ XAM: selective import redirection.

## Build

Arch: `clang cmake ninja libxi gtk3 libxss libxtst libpulse alsa-lib libxkbcommon xorg-server-xvfb`.

```sh
tools/xd doctor                              # what is missing (tools, submodules, assets) + fix; exit 1 if blocking
git submodule update --init --recursive      # 1× (--depth 1 OK)
python3 tools/sous_modules.py               # optional: sparse-checkout (thirdparty tests/docs/examples + dxc-bin non-Linux-x64 binaries; ~-250 MB; `--reset` = full tree); `.gitmodules` `shallow = true` → depth 1; `tools/xd worktree` applies it
python3 tools/sous_modules.py --avec catch2   # `update = none` submodules (catch2 = runtime tests, auto by `runtime.py test`): not cloned by default, out of runtime fingerprint
cd dashboards/2.0.13604.0                # assets/ required
python3 ../../tools/regen_xam_modules.py     # codegen dash+XAM+XUI, ~10 s
cmake --preset linux-amd64-relwithdebinfo && cmake --build --preset linux-amd64-relwithdebinfo -j12   # ~10 min
./run_headless.sh 40 essai                   # → runs/essai.png ; DASH_AUDIO=nop (common/src/null_audio.h)
```

- Avatar editor code (`avatar/generated/`, not versioned since 15/12): `tools/xd build` runs `runtime codegen avatar_manifest.toml` (~3 s) once `avatar/assets/AvatarEditor.xex` exists (linked from user data); byte-identical to the old versioned copy. Kinect ID (`biometric/`, `assets/BiometricSetup.xex`): same.
- **Assets** (outside repo): `assets/{dash.xex,flash/,sep/}`; `sep/`: `Guide.AvatarMiniCreator.xex dashnui.xex nuihud.xex dash.nuihub.xex Guide.NuiTroubleshooter.xex Dash.NuiTroubleshooter.lex dash.NuiFirstUse.xex dash.natalpregame.xex dash.firstuse.xex Dash.FieldCalibration.lex Dash.Kiosk.lex Dash.AttractionScreen.xex dash.ExtraAVCodecs.xex Dash.MP.Offline.lex livepack.xex Xam.Community.xex Xam.LiveMessenger.xex Xam.WordRegister.xex natalsu.xex` (19, copies of `20352400/` from update; any one missing → codegen fails « DLL XEX not found »; `tools/xd doctor` checks every `file_path` of the manifest). Codegen refuses symlink leaving `assets/`.
- **Runtime**: nothing to run. `runtime.py ensure` called by Dashboard configure, `recipe_build.py`, `regen_xam_modules.py`, `port_dashboard.py`, `make_appimage.sh`. sha256 fingerprint (`src include resources cmake CMakeLists`, internal thirdparty, submodule commits, compiler, options) vs `out/runtime/stage/fingerprint.json` → incremental Ninja `out/runtime/build` (Release, `-march=x86-64-v2`) → `stage/` (`bin/runtime`, `lib/libruntime.so`, CMake package, headers). Targets `runtime::cli` (codegen tool, exe `runtime_cli` → `bin/runtime`)/`runtime::runtime` (lib); Linux x86-64 + Vulkan only, Tracy OFF (`RUNTIME_ENABLE_TRACY`); include .cmake before `generated/runtime.cmake`. CLI: `ensure [--force] | status | fingerprint [--codegen] | test`. Log `out/runtime/build.log`.
- ⚠ submodule commit change: seen by fingerprint, not by configure deps → `runtime.py ensure`.
- `xd_runtime_beside(cible)`: `libruntime.so` copied next to exe (RUNPATH `$ORIGIN`, ✗ `LD_LIBRARY_PATH`). 1 runtime per copy: Dashboard, `libdash_*.so`, title-mode games.
- `--codegen` fingerprint (without kernel HLE, audio, GPU, UI, input) = game cache key; kernel tweak → recompile without codegen (~20 min saved; `build.ok` carries full fingerprint).
- MMIO accesses (GPU `7FC8`-`7FCF`, XMA `7FEA`; base register tracked from `lis`/`oris`/`ori`/`mr`, or `eieio` next) → `RT_MM_{LOAD,STORE}_*` (range callback, no fault; no range registered = read 0, write dropped: native rendering before `VdInitializeRingBuffer`). 18-22/12 ✗: prefix length fixed at 9 in `context.cpp` after the `REX_` → `RT_` rename → D/X-form accesses emitted as plain memory (KA: 0 of its `lwz`/`stw` marked) → page fault decoded by `mmio_handler.cpp`, which only knows `mov`/`movbe` → crash when clang folds the load (`or mem,reg`: XAM `819D7080`, oracle). Fixed 22/12 (`mmio_access_test.cpp`, `mmio_load_test.cpp`); game caches generated 18-22/12 regenerate by key.
- Codegen 1 module: `python3 tools/runtime.py runtime codegen dash_manifest.toml` (⚠ isolated `--target`: see `xam_recompile.md`).
- On-demand tools: `tools/build_xexinfo.sh` (XenonRecomp `ddd128b` → `third_party/XenonRecomp`), `tools/build_xenosrecomp.sh` (compiles `xenosrecomp/`, submodules required).
- Runtime history: `git log -- runtime/<p>` from the import `5aeab707` (24/12: one commit, earlier history squashed). ⚠ Runtime-era hashes that no longer resolve (e.g. `d787e8fe`, `6ae5586d`): only in `work/archives/avant-reecriture-contributeurs-2026-12-24.bundle`, ✗ merge it.
- Tests: `python3 -m unittest discover -s tools/tests`; `runtime.py test` (`out/runtime/tests`; 23/12: 1762 cases, 0 failure, 6 skipped; incremental: `ninja -C out/runtime/tests`, then `ctest` there).
- Build logs: `out/build/<preset>/logs/`; `--log_level=trace`.
- `ccache` (if installed; `XD_NO_CCACHE=1` to skip): `xd build` disables PCH (`CMAKE_DISABLE_PRECOMPILE_HEADERS=ON`), `CCACHE_BASEDIR` = repo root → Dashboard + avatar objects shared across worktrees. Measured 12/14: fresh worktree 29 s (470/472 hits) vs 431 s; cold cache +60 % (664 s). Runtime keeps PCH: cached only when rebuilt in the same directory. ⚠ `XD_NO_CCACHE=1` changes the runtime fingerprint → full runtime rebuild; to time a build: `CCACHE_DISABLE=1`.
- Recompiled code (`runtime_apply_target_settings`): `RUNTIME_CODE_MODEL` = `small` (23/12; `large` before = 10-byte absolute address per call, needed only above 2 GB of code); overflow = link error, never silent.
- ⚠ Never share PCH objects across directories: clang PCH stores absolute paths → `redefinition of ...`.

### Without host toolchain (SteamOS): podman

`tools/container/build_appimage.sh` (host): image `localhost/xenondash-appimage-builder` from `tools/container/Containerfile` (Ubuntu 24.04, clang-20; rebuilt when the file's sha256 changes) → runs `in_container.sh`; ccache `~/.cache/xenondash-ccache` (`XD_CCACHE_DIR`), `XD_WORK_DIR`.
`tools/container/in_container.sh`: runtime+Dashboard+avatar editor+Kinect ID (each if its `assets/*.xex`; ✗ run)+AppImage (repo mounted at same path; `work/` only if it exists).
Tracked binaries: only `runtime/tools/binutils/powerpc-none-elf-{as,ld,nm}` (PPC tests, fallback: `ppc_test_pipeline.cmake` prefers system `powerpc*-linux-gnu-*`/`powerpc-none-elf-*`); `tools/tests/test_depot.py` fails on any other.

## Porting a new version

`tools/port_dashboard.sh firmware/<v> <v>` (`port_dashboard.py --help`). Procedure: `historique/technique.md`. 13604: package `su20076000_00000000` sha256 `a2e9b70c…`, 3 iterations, ~4 min.

## Recompiled XAM

13604: `xam_recompile.md`. 17559 prototype (XAM module of `2.0.17559.0` manifest, postponed): `tools/codegen_module.py`, 19972 fn, 906 kernel imports supplied; `DASH_XAM_MODULE=1` loads, `=2` + entry `0x81696AF0` (7 threads); blocked: 1st thread reads `0x274` (uninit singleton: `Harddisk0\Partition1`, `Flash`, `Mu`, stubs). Dashboard imports bound to HLE at compile time → serving via XAM = `RT_HOOK_RAW` + `XexModule::GetProcAddress`.

## Kernel and HLE: fixes and causes

Archived: `historique/technique.md`.

- Kernel coverage (`work/dash_coverage.tsv`, ⚠ ignores overrides in `common/src/kernel_*.cpp`: ELF interposition on `libruntime.so`, `RT_HOOK_RAW(__imp__N)`): real gaps of `dash.xex` = coverage diff − overrides; variables (`XboxKrnlVersion`, `VdGlobalDevice`…) and `sprintf` ✓ already in `xboxkrnl_module.cpp`/`_strings.cpp`.
- ✓ 6/12 runtime: `XeCryptDesKey/Ecb/Cbc` (single DES, state = 16 subkeys), `XeCryptHmacShaVerify` (recompute + compare), `XeCryptBnQwBeSigVerify` = TRUE (like `BnDwLePkcs1Verify`, ✗ MS key), `NtDeleteFile` (VFS `DeletePath`; missing 0xC0000034, denied 0xC0000022), `NtSetSystemTime` (0xC0000061, host clock untouched; Dashboard exception: `xam_services.md` « Console clock »), `KeSetPriorityThread` = `KeSetBasePriorityThread`.
- ✓ 22/12 runtime, causes found by reading then measured: guest clock 1-16 % slow under `mftb` loops, fast between threads (truncated deltas summed) → fixed origin, no lock (`clock.cpp`); physical free gave the pages back before zeroing them (0.3-2.6 % of live allocations wiped in a 2-thread test) → view first (`PhysicalHeap::Release`); thread suspended twice never restarted; `DeleteFile` (disposition class 13) and `FILE_DELETE_ON_CLOSE` said success without deleting → deleted at last close, non-empty directory 0xC0000101, read-only 0xC0000022, reopened meanwhile 0xC0000056; emptying a folder (find, delete, find next) skipped 1 entry in 2 (index in the live list) → order numbers (`Entry::IterateChildren`); `RtlCompareString` compared the ANSI_STRING structures, not the strings (every name = `.`: XAM never emptied a folder); an entry lives until its last file closes (`File` ctor/dtor); rename left a wrong name in listings and replaced an existing target (→ 0xC0000035 unless asked); reads of 2 files of one STFS package mixed (7 %) → `pread`. ✗ known, left: guard pages and `NtProtectVirtualMemory` read-only pages are reopened on write (`Memory::AccessViolationCallback`: XEX `.rdata` relies on it ?); `vpkd3d128`/`vupkd3d128` type 6 (4:20:20:20) lanes doubtful, no test vector.
- ✓ 23/12 kernel VARIABLES imported but not provided (`UsbdDriverLoadRequiredEvent` 0x2F1, `StfsDeviceErrorEvent` 0x2DC, `XboxKrnlBaseVersion` 0x157, xam 0x3DB): loader wrote `D000BEEF|ordinal<<16` = a valid address of the game's physical memory → XAM's task dispatcher (`sub_81890DE8`, waits on 17 objects of `81BFB764`, #6 and #8 = those events) got `C000000D` at once as soon as game data lay there: endless loop (93 % of a core in KA), NO XAM task dispatched, 8 bytes of game data overwritten by the object header. Now: both events provided, any other variable = zeroed 0x100 block shared by all modules (`KernelState::MissingVariable`, log `not implemented: zeroed block`).
- ✓ 24/12 host waits (`threading_posix.cpp`): 1 path for single, multiple, alertable, `SignalAndWait`, `AlertableSleep` = `PosixConditionBase::WaitUntil`: 1 `Waker` (semaphore) per wait, registered in each object, woken by `WakeWaiters()`; ⚠ new object kind or state change = call it (nothing polls any more). Before: 1 ms polling of `WaitAny`/`WaitAll`/alertable waits. Micro-bench: idle 880-913 → 1 wakeup/s, `WaitAny` round trip 1.5 ms → 16 µs. RADV desktop, `LD_LIBRARY_PATH` = old/new library: Dashboard menu idle 17 000 → 11 300 wakeups/s, CPU 54 → 48 % of a core (2 pairs, same image); Crackdown hall 32 700 → 26 000 wakeups/s, FPS and CPU unchanged (1 comparable pair). Left: fence loop of the Dashboard → `ngpu_core.md` « Architecture »; 188/s per thread = audio period. Defects fixed, each measured on the old library: auto-reset signal given back by a `WaitAny` left the next waiter asleep (49/50, endless without timeout); alertable wait with 0 delay on a signaled object = timeout; `SignalAndWait(E, E)` = timeout; thread killed while waiting kept the next signal. Locks: objects by address, then `AlertSource::mutex`. Tests `core/wait_wakeup_test.cpp`. ✗ known, left: `DASH_TITLE_SWAP` re-registers every 50 ms (`g_sliced_waits`: `PulseEvent` between 2 slices missed ?); thread killed by another OUTSIDE a wait can abort the process (asynchronous cancellation through a `noexcept` function; old library too); ✗ Deck.
- ✓ `RT_EXPORT_STUB_RETURN(…, 0)` instead of `RT_EXPORT_STUB` (r3 unchanged = random return): Hal{OpenCloseODDTray,RegisterPowerDownCallback,SendSMCMessage,RegisterSMCNotification,…}, XAudio{Begin/EndDigitalBypassMode,SetSpeakerConfig,SubmitDigitalPacket}, Vd{EnableClosedCaption,EnableHDCP,RegisterHDCPNotification,SendClosedCaptionData,SetCGMS/Macrovision/WSSOption,GetClosedCaptionReadyStatus}, Ani*, Etx*, Dump*, `KeEnterUserMode`; ⚠ `Drv*Callback` keep r3 = arg1 (residual r3 = non-null pointer read as failure by XAM; return 0 → `signin`/`signed_in` KO + main thread 91 %, bench 6/12; now `RT_EXPORT_NOEFFECT(…, ctx.r3.u64)`); `VdEnumerateVideoModes`/`VdGetDisplayDiscoveryData` = 0xC0000001.
- ✓ `LDI*` (LZX, persistent lzxd per handle) already in `common/src/xam_kernel_stubs.cpp` (coverage table wrong). ✗ still stubs: `XeCryptHmacMd5*`, `XeCryptBnQwNe{ModExp,ModExpRoot,ModInv,ModMul,RsaKeyGen}` + `XeCryptBnDwLeDh*` (✗ signature verified, callers: `DhModExp` 11) + `XeCryptBnQw_Swap{LeBe,DwQw}` (✗ semantics verified), `XeKeys*` other than those listed in `xam_recompile.md` « Coverage » (✗ fabricated key: failure), `XexLoadImageFromMemory`/`XexTransformImageKey`, ~500 other `xboxkrnl` never reached on bench (list: `[gel]`/`STUB` in log).
- ✓ Bench 60 s 7/12: 48 distinct `STUB` → 43. Hooks `common/src/kernel_stubs.cpp`: `XAudioSetSpeakerConfig`/`GetSpeakerConfig` (value kept, default `0x00010001`), `XAudioSetVoiceCategoryVolume` (0, no effect), `XGetAudioFlags` (0 ? unmeasured), `XamContentRegisterChangeCallback` (0, callback never called); `dash_launch.cpp`: `XamLoaderGetPriorTitleId` = `DASH_RETURNED_FROM` (hex 8 digits, else 0). `XamPackageManagerFindPackageContainingIndexedXEX` without sensor → `0x80070490` ? (log keeps « STUB », emitted by HLE before hook). ⚠ `Drv*Callback` keep r3 = arg1 (return 0 breaks signin, `63d3b181`).
- ✓ `ExExpansionCall` hook (`common/src/kernel_stubs.cpp`): sole id `0x50563033`; fn 1 no buffer (dash `sub_922A6348`, hud `sub_913F94A0`: r3 < 0 → HUD message), fn 2 `&status` of the 20-byte digest check at package mount (XAM `sub_8185D860`: 0 / 0x80070005), fn 3 16-byte license entry copy (`sub_8185D5F0` ← `sub_8185D7D0`: 16 entries at header+0x22C, id −1 = licensed), fn 4 `&license bits` of arcade package 0xD0000 (`sub_8185D860`, `sub_8185DBF0`). XAM re-reads the buffer, never r3 → buffer untouched + 0; stub left r3 = id (> 0): same outcome. Bench 11/12: 25 calls (fn 3 + fn 2 per mount; entry `FFFFFFFFFFFFFFFF 0 0`, status 0).
- ✓ 24/12 `ObDereferenceObject` (`xboxkrnl_ob.cpp`) releases only an object already bound to that address, ✗ creates one. Cause of `en-tête périmé` (lr `81860590/818605E8/8185F18C/8186354C`): XAM refs/derefs the STFS device (zeroed memory) → throwaway XEvent destroyed at once, signature + dead handle left (measured, gdb).

## Player profile, achievements and content

6770 (HLE): `historique/technique.md`. 13604: recompiled XAM, `xam_recompile.md` « Profile / storage ».

## Launching games (`common/src/dash_launch.cpp`; continued: `jeux.md`)

- Registry `<game_data_root>/games.toml` (reread on each open): `[game.<TitleID>]` `name`, + `native="cmd"`(+`cwd`) | `xenia="p"` (`--dash_xenia`, `DASH_XENIA`, `[xenia] command`) | `recipe="dir|default.xex|ISO"`; `type` (default `arcade`), `icon`/`spa`, `keep_ld_library_path`, root `library = true` (« My Games »). Key `disc` removed (21/11: `XamLoaderGetMediaInfo` = no media, `DvdTrayState` → recompiled XAM, HLE fallback 0 = closed; notif `0x8000000D` once per run, param 0 = no media, 1.5 s after the last listener created).
- Triggers: `XamLoaderLaunchTitle(Ex)` (TitleID in path), `--dash_launch=<ID> [--dash_launch_delay=5]`.
- Mechanism: detached supervisor (`/bin/sh -c`, new session), Dashboard `_Exit` (2 Vulkan windows/2 audio drivers block) → `(unset LD_LIBRARY_PATH; cd cwd; cmd)` → relaunch same exe+args (except `--dash_launch*`) + `DASH_RETURNED_FROM=<ID>`; exit code ignored; returns to Games. Logs « LANCEMENT de », « superviseur : sh -c ». Hooks replace runtime `LaunchTitle(Ex)`.
- ⚠ Detached build (`recipe_build.py`, setsid, survives Dashboard exit/relaunch) runs tools served by the AppImage FUSE mount (`runtime-<v>` link → `/tmp/.mount_*`: toolchain, XenosRecomp, `usr/lib/compat` libstdc++); mount dies w/ its AppRun → SIGBUS (-7) on 1st non-resident page. AppRun `wait_builds`: stays (no window) while any `games/*/build.lock` held (flock -n poll 2 s; TERM/HUP exit).
- Build/launch messages = XAM message boxes (`dash_xam_hud_ui.cpp`), text by console language (`dash_i18n.{h,cpp}`, XConfig 3/0x0009: en fr de es it pt, else en). Failure `kind` (unsupported unusable toolchain timeout build) → 1 sentence; French technical cause → log + `failure.json`. Start box deferred to 1st stage after scaffold or 30 s (Deck 11/12: refused game = start box then fail box ~15 s later, 2nd refused by XAM r3=5). Hub call → `FailBuild` saves `current_build.json` (`kind`) + relaunch; only new instance shows box. ✗ `notify-send` except « est prêt ». `progress.json` removed before fork (stale « echec » read 15 ms after start). Start box: no progress (XAM box text frozen at creation) → announces 1 toast per stage (`StageKey` = index/stage, ✗ 10 % slices) + « select the game again »; reselect during build → `status_seq`++ → status box (step, %, elapsed, ETA; snapshot at open); relaunch `DASH_RETURNED_FROM=build_status`, `ResumeBuild` sets `status_seq`=1 unless `build_started`. Library « Play Game » (`XamContentLaunchImageInternal{,Ex}`, `dash_library.cpp`): ✗ relaunch (dash not black, unlike hub): `LaunchGame` returns → E_FAIL → dash error box (`XamShowMessageBoxUI`, same thread) answered without display (`DismissNextMessageBox`); refusal/failure box per `fail_seq`. Hub path (`LaunchTitle*`, `tl_hub_call`) still relaunches. `DASH_TEST_BUILDBOX=status`. ? real « active downloads » Guide entry (XAM queue) not done.
- 6770 (imports, disc, « My Games », ArcadeInfo.xml, HLE profile/GPD): `historique/technique.md`.

## Controls (`common/src/dash_input.h`, replaces runtime mapping)

SDL gamepad. Physical QWERTY keyboard: arrows=D-pad, Enter/Space=A, Esc/Backspace=B, X/Y, Q/E=LB/RB, 1/3=LT/RT, Tab=Back, P=Start (« Done »), WASD=left stick, Shift+arrows=right stick, G=Guide (Steam running: Back+Start = Guide, `xam_services.md`), F11=window mode, F6=rescan games (`bind_rescan_games`). `--keybind_a=Return,Space`.
Pads: external pad N = guest user N (`SlotAssignment`), up to 4; Steam Deck built-in controls (`28DE:1205`, same identity under Steam Input, Game + Desktop mode) = user 0 too, take no number (`DeviceInfo::builtin`: Deck + 1st external pad = player 1, else a game asked for sign-in on A from the « second » pad) (✓ catch2, ? Deck); every one drives the Dashboard and the Guide, as on console (measured on bench with 2 virtual pads, signed in or not). Session log: `[input] première entrée reçue de …` = SDL got ≥ 1 button/stick from that pad; pad opened but line absent after presses → device side (kernel `xpad`, Steam), not the Dashboard. Measured on Deck desktop mode, Steam running (24/12, PDP Afterglow 0E6F:02B8): USB present, interfaces held by SteamOS kernel driver `xbox-gip` (not `xpad`), only event node virtual (`/devices/virtual/input`), 0 bytes on presses, Steam closed too. `dmesg`: `Fragmented message queue is full`, `gip_security_exchange_rsa: send message failed: -114` = driver's security handshake fails → pad never reports; kernel side, no Dashboard fix. No fallback: its `xpad` has only Xbox 360 aliases for 0E6F (`icFFisc5D`), bind refused (kernel `7.2.15-valve1-neptune-72`). Needs a SteamOS fix or another pad.

## AppImage

`tools/make_appimage.sh 2.0.13604.0 [--no-strip|--no-build-tools|--no-toolchain]` → `out/appimage/XenonDash-Kinect.AppImage` (single; `tools/xd appimage`, worktrees included, writes it in the main checkout, no other copy = file to transfer to Deck, free renaming; without FUSE: `APPIMAGE_EXTRACT_AND_RUN=1`).
- Embedded build: `out/build/linux-amd64-relwithdebinfo` (`out/build/native` only if CMakeLists has `option(DASH_NATIVE_GPU … ON)`: not the case for 13604, native via compile definition); `BUILD_DIR=<nom|abs>`, `AVATAR_BIN=<p>`. Refused if Dashboard older than runtime.
- Content: `usr/bin/{dash,avatar}`, `libdash_*.so`, `libruntime.so`, AppRun, `.desktop`, icon, `games.example.toml`, import (`port_dashboard.py` extract/assets, `stfs.py`, `xex_resource.py`, `xzp_alias.py`, `xexinfo`, `dash_shaders.py`, `hud_shaders.py`, XenosRecomp, `dxc-linux`, `xxhsum`), recompilation chain. 0 MS files. `appimagetool` requires `file`, `rsvg-convert`. Log lists « module recompilé embarqué ».
- Host: Python 3, Vulkan GPU, FUSE 2, official 13604 update.
- Import: update given as `.zip`, or found beside the AppImage (only an archive holding `$SystemUpdate/` or `dash.xex`), is unzipped (`unzip`, else Python `zipfile`: NixOS) into `.part`, renamed once complete; `xenondash_import.py` checks XEX2 mark + PE image from `xexinfo` before shader extraction (clear message).
- 1st launch: without `~/.local/share/xenondash/2.0.13604.0/{dash.xex,.ready}` → path asked (zenity/kdialog/console) → `xenondash_import.py` → SPIR-V shaders (~20 s) → `profiles/`, `games.toml` → launches `--game_data_root`. Options `--import p --modules d --fonts-dir d --shrdres-xam --reimport --data-dir --games-dir --regen-shaders --help`; `XENONDASH_DATA`.
- Tests: `tools/test_appimage.sh <v> xebuild-6770` (temp HOME), `dashboards/2.0.13604.0/e2e_natif.sh`.
- ⚠ personal use: never version/publish (translated MS code).

### Launch screen

- `tools/splash/` → `usr/bin/xd_splash` + `usr/share/xenondash/splash.ttf` (build host `fc-match 'Noto Sans'`, `SPLASH_FONT=<ttf>`; fallback: host fonts). SDL3 static from runtime stage (no SDL renderer) → CPU drawing (`splash_draw.h`, original artwork) copied into a Vulkan swapchain, 30 fps.
- Input = session log only (no Dashboard/runtime change): AppRun `XenonDash : dezippage de` / `étape {import,verification,demarrage}`, `[shaders] à générer : <parts>`, `[shaders] <part> : …`, `[shaders] traduction i/n` (sub-batches cumulated), `[port] === …`, `[import] ÉCHEC`. Changing one of these lines → `splash_model.h` (`tools/tests/test_splash.py`).
- Quits at `[ngpu] première image présentée`; failure → error screen until key/button (2 min max, AppRun waits); quits if AppRun dies.
- Log read by its own thread from process start (✗ after SDL/Vulkan init: lines then arrive in one batch → null durations).
- Time left: measured durations in `<XENONDASH_DATA>/splash.times` (s per shader, zip, import, check, boot); Deck defaults 0.07 s/shader, boot 9 s.
- Off: `XENONDASH_SPLASH=0`, `XENONDASH_NO_LOG=1`, no display, `--build-game`, `--regen-shaders`, `--games-dir`, avatar/biometric relaunch. Windowed if `--no-fullscreen` or `fenetre.txt`=0. `kinect_access.sh ensure` runs before it (password prompt); stopped before `ask` dialogs.
- Visual check without display: `xd_splash --log <log> --capture f.ppm --size 1280x800`. ✓ AppImage under Xvfb+lavapipe (first launch + plain launch); ? Deck (Desktop, Game Mode): focus handover, gamepad on error screen, estimate accuracy.

### Logs / diagnostics

- Per launch: `~/.local/share/xenondash/logs/xenondash-<date>-<pid>.log` (`latest.log`, 10 kept): header (commit+fingerprint `usr/share/xenondash/build`, system, glibc, Wayland/X11, `VK_ICD_FILENAMES`), stdout/stderr AppRun+import+Dashboard (`tee` on fifo), code/signal (AppRun waits, ✗ `exec`), runtime log (`logs/.runtime-*`, `--log_flush_interval=1`).
- Fatal signal: `*** XenonDash : plantage, signal` + host stack (`common/src/crash_trace.cpp`, `DASH_CRASH_TRACE=0`); notification. `XENONDASH_NO_LOG=1`: old mode (`dash.log`).
- `--kinect-test`: embedded `kinect_probe check` (after `kinect_access.sh ensure`): camera, depth 2 s, motor, mics 3 s (firmware loaded from `xam/natal/audios.bin`, Dashboard copy); code 0 = full sensor.
- `--diag`: launches `XENONDASH_DIAG_SECONDS`=60, SIGTERM (SIGKILL +10 s) → `logs/diag-<date>.txt` (CPU, RAM, DRM, `vulkaninfo`, libstdc++, `--kinect-check`, data, shaders, key lines + full log) = FILE TO SEND; `-image.ppm` (frame 600).
- AppRun options are read anywhere in the arguments; unknown ones (runtime cvars, `--no-fullscreen`) are passed to the Dashboard in order.
- Window mode: `F11` cycles windowed → borderless → fullscreen (hot, persisted; Deck: Steam Input binding or Steam+X keyboard). Dashboard menu (✓ bench 19/12): Console Settings > Display > row `Window Mode` replaces `Reference Levels` (3 choices Windowed/Borderless/Fullscreen, 12 languages; bench: page + `Current Setting` + `[fenetre]` log ✓; windowed switch ✓ user 19/12; borderless/fullscreen exclusive not reported). Mechanism: Dashboard NEVER reads `flash/consoles.xzp` (atime); its XUI resources = XUIZ archives embedded in `dash.xex` image (consoles @92DD2F80, 817395 B, 26 archives step 0x80) → `common/src/dash_flash_patch.cpp` patches in guest RAM at `OnPostSetup` (in place, same offsets/sizes ⚠ recompacted archive breaks System Settings; entries padded with zeros; ja/ko shortened, CSettings table donors 483/482/478 blanked if too long); `DASH_NO_WINDOW_MODE_ROW=1` disables. Strings: `dashSysCslSetOutputLevels.xur/.xus` + `dashCSettingsStrings.xus` 477/479/480/481 (shown only with AV pack 4/6/8, ours = 8). Get/set = XConfig 3/0x0029 (`kernel_xconfig.cpp`): level written by `sub_9225CF38` (field = 2×pack bits, list idx 2→1, 1→2, 0→3), hook decodes → `RuntimeApp::SetWindowMode` (cvars `fullscreen*`, persisted in `<DataRoot>/fenetre.txt` 0/1/2, reread by `InstallWindowModePersistence` at boot; ⚠ `<app>.toml` is in the read-only AppImage mount: `SaveConfig` failed there, Deck 19/12), nothing stored in XConfig. Exit hook `LeaveExclusiveFullscreen` (all exits: `_Exit` skipped SDL teardown → screen left in the exclusive mode = « freeze » of Turn off console, Deck 19/12 ?). ✗ host F10 dialog removed. Cvar `present_aspect` = `auto`|`W:H` (presenter and native_gpu `VkPresent`, `--present_aspect=21:9`) forces the picture shape; normally the shape = chosen Screen Resolution (cvar `present_mode_size`, `xam_services.md` « Display »). Modes (persisted): windowed = `fullscreen=false`; borderless = `fullscreen=true fullscreen_exclusive=false` (default, desktop-sized, no display mode switch); fullscreen = `fullscreen=true fullscreen_exclusive=true` (display mode switch, `resolution` cvar picks the mode).
- `--checklist`: Dashboard until closed, sensor recorded (`DASH_KINECT_RECORD`, `logs/records/<stamp>`, `XENONDASH_CHECKLIST_RECORD_N`=1800), then `tools/deck_checklist.py` reads the session log (mics, cadence, avatar editor, freezes), asks o/n for the rest → `*-checklist.json`; Linux side `tools/xd deck-report <json> --apply` fills the table in `REPRISE.md`.
- Render always logged: surface, swapchain, 1st frame, acquire/present errors, % non-black pixels (frames 1,10,60,300,900,/3600); close attributed (« Window close requested by the window system » vs « SDL quit request »).
- RADV+Wayland without session (dev, Renoir): `tools/xd radv` (`tools/radv.py`) = weston + pulseaudio (versions of the moment, older ones purged) extracted privately (`~/.cache/xenondash/radv`, `pacman -Sp` URLs, gpgv), `weston --backend=headless --renderer=gl --shell=kiosk-shell.so --debug` (`--debug` required by `weston-screenshooter`), client `WAYLAND_DISPLAY SDL_VIDEODRIVER=wayland VK_ICD_FILENAMES=…/radeon_icd.json`. Xvfb+RADV impossible (✗ DRI3). Run-time dirs in `/run/user/$UID/xdradv-*`, removed at the end.

### Steam Deck

- Portability: ELF glibc lowered to `GLIBC_2.2.5` (`tools/appimage/glibc_compat.py`, `GLIBC_MAX`), compat libstdc++ `usr/lib/compat`, toolchain `toolchain/real/bin`; recompiling a game ⇒ SteamOS ≥ 3.9: glibc warning threshold 2.41 (`GLIBC_MAX`) for Dashboard/runtime, 2.43 (`GLIBC_MAX_TOOLCHAIN`) for `toolchain/` (cmake's `libcurl.so.4` requires `GLIBC_2.43` `__memset_explicit_chk`, no older version).
- Games from AppImage (`Play Game`, `--build-game <ISO|dir>`): `toolchain/bin` (`LD_LIBRARY_PATH` wrappers, clang/lld/cmake/ninja/pkg-config) + `toolchain/sysroot` (glibc/Linux/libstdc++/X11/Vulkan/libusb/xxhash headers, crt, libs); AppRun: `CFLAGS/CXXFLAGS=--sysroot`, `LDFLAGS=-fuse-ld=lld`, `CMAKE_PREFIX_PATH`, `PKG_CONFIG_{LIBDIR,SYSROOT_DIR}`. Post-link `recipe_build.py:portable_bin`: copies compat libstdc++ (`XD_COMPAT_LIBS`, prepended to `LD_LIBRARY_PATH`), lowers glibc (`XD_GLIBC_COMPAT`).
- Title mode: `XD_XAM_LIBS=<AppImage>/usr/bin`, `XD_XAM_DATA=<données>`; embeds `common/`, `13604/src`, libmspack headers, `runtime/src/kernel/*/export_table*.inc`, `out/runtime/stage` at repo paths (✗ runtime rebuild). Cache `~/.local/share/xenondash/games/<ID>/<clé>/` (recipes: `min_disk_gb` = 4 free, `XD_MIN_DISK_GB` overrides).
- Usage: Desktop Mode, AppImage + 13604 update in `~/XenonDash/`, `chmod +x`; games in `~/XenonDash/Games` (F6); Kinect plugged in BEFORE (temporary ACL, `passwd` required for `deck`; Game Mode: `--install-udev`, → `kinect_voice.md`); Steam: non-Steam game; without FUSE: `APPIMAGE_EXTRACT_AND_RUN=1 %command%`.
- Build 1/12: 203598328 B (733 MB uncompressed, toolchain ~450), sha256 `d8b383fe…6108c9b`. Measured off-Deck: Kinect Adventures! built from AppImage, `/usr/include` hidden: 66077 fn, 793 shaders ✓. Measurements: `historique/{technique,reprise-2026-12}.md`.

## Versions

| v | state | notes |
|---|---|---|
| **13604** Kinect | priority: XAM, native, HUD, profile, Guide, avatar, games | 32640 fn (10 unresolved, 407 via pointer); `su20076000_00000000` with `$flash_{dash,xam}.xex`; ✗ `DASHUSER:\ThematicSkin`/`VisionEffect` |
| 6770 Blades | OK HLE, native possible (`-DDASH_NATIVE_GPU=ON`), postponed | 24669 fn; XAM = encrypted base 1888+delta → HLE; `shrdres.xzp` from 17559 converted; 1 profile, ✗ sign-in screen |
| 17559 Metro | palier 1 in HLE (UI, profile, Skate); recompiled XAM = manifest module, prototype; postponed | 38105 fn, 516 XAM imports, 284 kernel; empty timezone names (Clock crash, cause ?); « Play Skate » → empty scene; tabs ? |
| 9199 NXE | ✗ ported | last NXE (7357-9199) |

Rule: 1 version per UI (6770 Blades, 9199 NXE, 13604 Kinect, 17559 Metro), 1 folder `dashboards/2.0.<v>.0/`, recompiled XAM everywhere, zero variants (XAM HLE = transitional step). Removed 10/12: 4532, 5759, 6717, 7258, variants `13604-xam` (→ `2.0.13604.0`), `13604-avatar` (→ `2.0.13604.0/avatar/`), `17559-xam` (→ XAM module of `2.0.17559.0`); 2255 never ported (`.xexp` on encrypted base 1888 without key). Frozen (6770, 17559): not rebuilt since 1/12. Data: `~/.local/share/xenondash/2.0.13604.0/` (AppRun renames old `2.0.13604.0-xam/` once).
Blades: fonts/flash via XeBuilds (`--flash-dir`).

## Inventory / addresses

`tools/re/function_inventory.py <module> --summary|--find|--role|--top|--top-calls|--tsv|--json` (`dash xam dash/{hud,signin,createprofile,gamerprofile,deviceselector,ximecore,vk}`).
13604: `9218EAB0` present (VdSwap), `921AE620` render/event loop (`ExCreateThread`, ctx `40004F18`), `92172B48` frame driver, `92173B80` pump entry, `9217F108` thread trampoline.

## Licenses

GPL-3.0 (Skate1Native code ← UnleashedRecomp); MIT/BSD/zlib/Apache/LGPL compatible, `ngpu_core/THIRD_PARTY.md`.
⚠ `TekRantGaming/Trials-ReVolution-Collection`: NO license (checked 2/12), no agreement → ✗ reuse its code. Its `sdk-patches/0001-0021` (entered `runtime/` via imports `3e7537e`/`9ffe3e4`) and our Vulkan port of its fixes (`72b3def`) removed 2/12. Remaining: our fork files (Linux port, `xenosrecomp/` 0003). `main` history (here and `xenondash-sdk`) rewritten 3/12 to remove it; ⚠ any earlier clone: re-clone, ✗ merge.
 Skate1Native/Trials = Runtime 0.10.0 `c94f5eb`, fixes in `runtime/`; upstream v0.12 ported 3/12 (last one taken; independent since 18/12, `NOTICE`, `PLAN.md` « Maintenance »).

## Known issues

- 6770 `9222D378→9222D328` `catch` funclet return ✗; Dashboard C++ exception fatal (✗ `RtlUnwind`).
- Lavapipe + emulated GPU: fence hang after a few tabs.
- `XboxKrnlBaseVersion`, `g_XuiAutomation`: declared zeroed (✓ 24/12, no warning). Runtime stub `HalGetCurrentAVPack` (13604 hooks it: `kernel_video_output.cpp`).
- 6770: shared icons = XAM 17559.
- 13604 native: ✗ ImGui (achievements overlay); progress via XAM box.

Docs before condensation: `git show 9aed018:docs/{technique,fusion_ports,inventaire_dashboard}.md`; prose version: `git show 41f1640:docs/<f>.md`.
