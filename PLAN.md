# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). History: `docs/historique/plan-2026-12.md`.

## Decisions

- Runtime: own `runtime/` (independent fork of ReXGlue since 18/12, no upstream tracking, `NOTICE`); XAM recompiled if full `xam.xex`, else HLE (6770).
- Native GPU (`ngpu_core`); game w/o native rendering = refused; Xenia/`xenos` = oracle.
- Optical drive empty and silent (simulation removed); games via `~/XenonDash/Games`.
- GPL-3.0; recompiled binaries = personal use, never published.

## Phases

✓ P0 multi-version, P1 STFS, P2 porting chain, P5 game launch, P6 AppImage, P7 native Kinect. ~✓ P4 recompiled XAM, P8 on-demand recompilation. P3 Blades: partial, postponed. ✗ 6770 on recompiled XAM (XAM = encrypted 1888 base + delta: full `xam.xex` to find); ✗ 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); ✗ port 9199 NXE.

## To-Do Kinect 13604 (priority; ~ = in progress/verify on Deck)

- ~ **Skeleton**: « 0 suivi(s) », black view, Hand Tracking → `REPRISE.md`.
- ✓ **SIGSEGV `DASH_FIRSTUSE=1`**: no longer reproduced (3/3, 3/12; 10/12 lavapipe 75 s, replay `rec5`: OOBE Welcome rendered, 0 crash; w/o sensor/replay → Welcome hub).
- ~ **Full calibration** (code 14, registration op 16): verify on sensor (`REPRISE.md`).
- ~ **Deck, AppImage 1/12**: post-sign-in freeze, Kinect Tuner settings, USB ACL access → validate Desktop + Game Mode.
- ~ **Avatar**: `AvatarEditor.xex` recompiled, ✓ bench, verify Deck. Left: Marketplace, branches `0x920E7EC0`/`0x92231D1C`, Family Settings, profile of lone pad 2 (`xam_recompile.md`).
- ? **« signed out » toast** (bench 15/12, `DASH_LOGON_TRACE=1`: Guide X → Yes = `XamUserLogon` flags `0x29` from `hud.xex` lr `913F9D80`): `sub_818B0200` queues `XNotifyQueueUI` 6-9 only if flag `0x20` clear (`r23 = ~flags>>5 & 1`, `818B0308`); `hud` and `signin` (`0x425`) both pass `0x20` → no toast, same recompiled code as console. `dash.xex` queues only type 34, `hud.xex` none. Switch Profile (bench 15/12, Player1 → « a »): `XamUserLogonEx` `0x25` then `0x425`, same `0x20` → no `XNotifyQueueUI`, no toast on captures: toast seen at switch (user memory) ✗ reproduced. Probably by design (toast = XAM-initiated sign-out, e.g. pad loss); ✗ measured on console. Not a runtime bug: no fabricated toast.
- ✗ **Xbox UI**: hub Achievements button; frozen box text (`XuiTextElementSetText`).
- ✓ **Profile**: `XamUserReadProfileSettings(Ex)`/`Write` → XAM (13/12, ✓ bench; `xam_recompile.md`).
- **Achievements** unlocked by a title: ✓ bench 23/12 (`xam_recompile.md` « Open »), Deck ✗; ✗ `XN_` notifications.
- ~ **Resolutions**: image shape and internal resolution follow the chosen mode (24/12, `ngpu_core.md`), Deck ✗; ✗ true 32:9 (wider field of view, per program: picture still stretched).
- ✗ **Media**: playback; sources Computer/Current Disc (`Portable Device` ✓ listed 16/12, `kernel_usbmass.cpp`); real drive `\Device\CdRom0`.
- ~ **Games**: Kinect Adventures! ✓ playable on bench 23/12 (5 activities played with a simulated sensor, `jeux_ka.md`), ✗ real sensor/Deck; Deck recompilation every launch (XenosRecomp SIGBUS ~59 %, failures now memoized: `jeux.md` « Open: Deck recompilation »); Trials Fusion race rendered 16/12 (lavapipe+RADV, Deck ✗, `jeux_generique.md`), VT page table + bloom veil fixed 20-21/12, left: outdoor composite white, 16-18 swaps/s median on Renoir (GPU-bound): `jeux_fusion.md`; Crackdown; real ISO/GOD → `jeux.md`.
- ~ **Kinect audio**: mics + « Xbox » voice ✓ Deck; audio calibration ✓ bench (fixed 14/12), ✗ Deck 15/12 failed, cause ? (`REPRISE.md`).
- **Kinect Hub, signed-in profile** (Deck 6/12): Avatar Editor and Achievements ✓ bench 23/12 (`kinect_ui.md`), hand press on Deck to verify; « Sign In » always shown = firmware. Kinect ID tile: recompiled 23/12 (`xam_recompile.md` « Kinect ID »), Deck ✗.

## Plan: full recompiled XAM + full HLE kernel

Goal: every XAM export served by recompiled `xam.xex`; every `xboxkrnl` export implemented (✗ invented return value); XAM resident for games. Out of scope: 6770 (✗ full `xam.xex`).
- ✓ P-A measure (stub warnings from logs; ✗ per-export counters, ✗ games): per-export counters (`RT_STUB*` in `runtime/include/runtime/hook.h`, HLE XAM dispatch); scenarios `--suite`, KA, Trials Fusion, Crackdown; table « Coverage » → `xam_recompile.md`.
- ~ P-B kernel HLE (17/12: `RT_EXPORT_NOEFFECT` = decoded no-op; done: Upnp/Etx/XInputd/IoDismount + 2nd batch (Hal*, Drv* r3 kept, Xex*, Vd*, XeKeys* 20/21/Ex*, Sata, DevAuth, Dump*) = bench stubs 31 → 3, list `xam_recompile.md` « Coverage »; left: `XeKeysGetKey` 57/65/66/56 (never fail, ✗ fabricated key), `XeCryptRotSumSha` (algorithm), `DumpGetRawDumpInfo` (r3 ≠ 0 boot path); games not measured): implement touched stubs by frequency; strict stub = log `[krnl] export non implémenté` + counter; `RT_EXPORT_NOEFFECT` explicit; virtual NIC (`Nic*`), `\Device\CdRom0` empty, host processes for launch. Exit: 0 stub touched, catch2 + `--suite` OK.
- ~ P-C XAM full (17/12: network 84 → 0 HLE imports, `xam_recompile.md` « Network »: DPC outside the global critical region (`FunctionDispatcher::ExecuteDpc`), `NetDll_WSA*` + BSD sockets → XAM, menus 10/10, 32/32 boots without hang; ✓ `XamIsUIActive` → XAM 17/12 (`DASH_UIACTIVE_HLE=1` fallback); ✗ launch (host processes)): per family (User/Profile, UIActive, packages, content/games, notifications, network, launch) `DASH_XAM_*=hle` off by default → XAM; delete dead HLE XAM files + `=hle` variables. Exit: 0 HLE XAM call on Dashboard/games, key screens captured.
- ✗ P-D XAM resident: `DASH_TITLE_SWAP` stays off by default; flag = avatar editor in process (`SwitchTo`, `libdash_avatar.so`, 17/12, see decision below), ✗ games. Measured with flag: 3 reloads, 0 SIGSEGV, RSS 598/615/607 MB (lavapipe). `DASH_TITLE_SWAP=0` now really off.
  - Decision 17/12 (user): single process (swap) retained, ✗ one process per title. ✓ 17/12 editor in process (`DASH_TITLE_SWAP=1`, `xam_recompile.md` « Title swap »: `libdash_avatar.so`, facade `avatar13604` linked in the lib, dash function table detached). Next: ✓ 18/12 anon drift fixed (`M_MMAP_THRESHOLD`), memfd punch ✓ (cause of the use-after-release: title-loaded modules `livepack`/`ExtraAVCodecs` unloaded at swap; `xam_recompile.md` « Title swap »), residual ~+2 MB/cycle, editor features, flag → default, then games (same mechanism, title handles closed); precondition games: one game end-to-end in bench (`e2e_jeux.sh` reads a missing `dash.log`: logs are `logs/.runtime-*.log`).
  - ✓ Decision 17/12 (user) sockets = option A: done (`ExecuteDpc`; `xam_hle.txt` empty).

## Maintenance

- ✓ 15/12: `dashboards/2.0.13604.0/avatar/generated/` no longer versioned (`tools/xd build` runs `runtime codegen avatar_manifest.toml`, ~3 s, byte-identical); still in git history (purge = force-push, user decision).
- ✓ Last upstream ReXGlue merge: v0.12 (`880528c8`, 3/12). 18/12: fork independent, `xd amont` + `refs/amont/*` removed, everything renamed `runtime` (namespace `runtime::`, sub-namespace `exec`, macros `RT_*`, options `RUNTIME_*`, tool `bin/runtime`).
- ~ Upstream v0.14.0 (`54dc932a`, 183 commits) reviewed 10/12: ported a114a9b6 (zero delay = yield, POSIX priority compare), 0eec4fa7 (`NtOpenFile` 6 args), 1266bae5 (`NtRemoveIoCompletion` 64-bit timeout), 43c2983d (FP mode reset after mid-asm hook); runtime 1722/1722, suite OK. 15/12: ported e2d2bee9 (events return previous state, `Event::Set/Reset/Pulse` → bool), f6681467 partial (semaphore count written on success only, `NtCancelTimer` 1 byte, `NtReleaseMutant` 2nd arg = pointer; ✗ previous mutant count: `XMutant` has no hold count), d48a36c4 minimal (no 2nd suspend signal if already suspended), PR #760 (XLIVEBASE `0x0005800E` mute list). N/A: 85857452 (our auto-reset hand-off = tickets, CS code predates upstream permit scheme), 971e765a (physical heap already under global critical region), PR #739 (texture cache of the runtime renderer, replaced by `ngpu_core`), PR #704 (`AddFolderContent`, our library has own packages). Later: suspended POSIX thread tokens (full d48a36c4 needs upstream `SuspendIf`), disc image/overlay mounts 9b562519/f24653ae/b9b8aaca.
- ✓ `work/notes/` distilled into `docs/` 10/12 (XAM ↔ kernel protocol, dashnui, HUD, Game Library…); notes deletable.
- ✓ XenonRecomp (`xexinfo`): pinned clone in `third_party/` kept (decision 10/12; `tools/build_xexinfo.sh`).

## Risks

Lavapipe freezes on transitions; Dashboard C++ exceptions fatal (✗ `RtlUnwind`); runtime stubs to audit; game recompilation time/disk.
