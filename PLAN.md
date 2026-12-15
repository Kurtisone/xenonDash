# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). History: `docs/historique/plan-2026-12.md`.

## Decisions

- Runtime: derived ReXGlue `runtime/`; XAM recompiled if full `xam.xex`, else HLE (6770).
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
- ✗ **« signed out » toast**: sign-out bypasses XAM step that queues toast; find other path (not in `XN_`).
- ✗ **Xbox UI**: hub Achievements button; frozen box text (`XuiTextElementSetText`); `XamIsUIActive` still HLE for resolution box relaunches.
- ✓ **Profile**: `XamUserReadProfileSettings(Ex)`/`Write` → XAM (13/12, ✓ bench; `xam_recompile.md`).
- ✗ **Achievements** unlocked by a title, `XN_` notifications.
- ✗ **Resolutions**: mode announced, render stays 1280x720 (32:9 postponed).
- ✗ **Media**: playback; sources Computer/Portable Device/Current Disc; real drive `\Device\CdRom0`.
- ~ **Games**: Kinect Adventures! intro+copyright (menu waits for tracked player); Deck 6/12 recompilation every launch: cache `683169d9` built 14:09 (5008 s), play adds missed shaders (3244 → 3252) → `Build.ok()` rebuild (normal) → XenosRecomp -7 (SIGBUS) ~59 % (1st DXC error; same input OK on PC) → failed, retried each launch; ? AppImage mount gone (Dashboard relaunched/closed during build), fix AppRun `wait_builds` 10/12 (`technique.md`), verify Deck; generic to improve: notifications, final render; Trials Fusion race scene black (`jeux.md`); verify on Deck one-pass continuations + in-game function harvest (14/12, `jeux.md`); Crackdown (dedicated recipe); real ISO/GOD.
- ~ **Kinect audio**: mics + « Xbox » voice ✓ Deck; audio calibration ✓ bench (step 1), Deck 6/12: back to menu (log expected).
- ✗ **Kinect Hub, signed-in profile** (Deck 6/12): Avatar Editor and Achievements tiles do nothing, « Sign In » always shown.

## Maintenance

- ✓ 15/12: `dashboards/2.0.13604.0/avatar/generated/` no longer versioned (`tools/xd build` runs `rexglue codegen avatar_manifest.toml`, ~3 s, byte-identical); still in git history (purge = force-push, user decision).
- ✓ Upstream ReXGlue v0.12 (`880528c8`): targeted merge done 3/12 (batches 1-3; rejected: v0.12 object/thread model, `b5c771f9` fabricated cert, signature already served by `kernel_localkey.cpp`); runtime tests 1707/1707; detail → `historique/plan-2026-12.md` « Entretien ». Track: `git fetch --no-tags https://github.com/rexglue/rexglue-sdk main:refs/amont/main` (⚠ without `--no-tags`: 40 upstream tags imported).
- ~ Upstream v0.14.0 (`54dc932a`, 183 commits) reviewed 10/12: ported a114a9b6 (zero delay = yield, POSIX priority compare), 0eec4fa7 (`NtOpenFile` 6 args), 1266bae5 (`NtRemoveIoCompletion` 64-bit timeout), 43c2983d (FP mode reset after mid-asm hook); runtime 1722/1722, suite OK. Later: CS/auto-reset handoff 85857452, suspended POSIX thread d48a36c4, event/mutant/semaphore return values f6681467/e2d2bee9, physical heap lock 971e765a, disc image/overlay mounts 9b562519/f24653ae/b9b8aaca, PR #704.
- ✓ `work/notes/` distilled into `docs/` 10/12 (XAM ↔ kernel protocol, dashnui, HUD, Game Library…); notes deletable.
- ✓ XenonRecomp (`xexinfo`): pinned clone in `third_party/` kept (decision 10/12; `tools/build_xexinfo.sh`).

## Risks

Lavapipe freezes on transitions; Dashboard C++ exceptions fatal (✗ `RtlUnwind`); runtime stubs to audit; game recompilation time/disk.
