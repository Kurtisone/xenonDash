# Resume

## State (2026-12-13)

- AppImage `out/appimage/XenonDash-Kinect.AppImage` (copy `~/XenonDash/XenonDash-Kinect.AppImage`, `tools/xd appimage`; native, XAM + avatar editor recompiled) validated Deck 27/11: hub, Guide, profiles, virtual keyboard, pads, libraries, Clock, resolution.
- Fixed 1/12 evening, RECHECK on Deck: post-sign-in freeze (`XamIsUIActive` = HLE ∨ XAM export `0x81BFCB8C`+164; `DASH_UIACTIVE_SCENES=1` = old criterion); Kinect Tuner in settings → XAM; Vulkan present w/ bounded wait (Wayland).
- Fixed 10/12, ✓ Deck: Kinect box black (stale XenosRecomp shipped by make_appimage → `banc.md`); KA rebuilt every launch: AppRun `wait_builds` (verify Deck, `PLAN.md`).
- Always-on logs: `[gel]` (`dash.xex` wait loop); `[nui] trame de squelettes` (6 states, on change + every 60 s). Deck: `~/.local/share/xenondash/logs/`, report `AppImage --diag`; summary `tools/xd log f`.
- Native Kinect served (host driver, kernel HLE, `dashnui` 30 fps, Kinect Guide, Hub, Tuner recompiled) → `kinect.md`. Kinect Adventures!: intro+copyright → `jeux.md`. Deck (glibc, libstdc++, sysroot, ACL) → `technique.md`.
- Single repo, runtime in `runtime/` (✗ SDK submodule, `sdk/`, `XD_SDK`). UIs: Blades 1888-6770, NXE 7357-9199 (✗ ported), Kinect 12611-13604, Metro 14699-17559. `2.0.13604.0` = only Kinect version (avatar editor in `avatar/`) (`main.cpp`: `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`).
- ✓ 4/12: skeleton tracked (state 2) on replay `rec4`/`rec5` in FIRSTUSE (`wt-squelette`); real sensor to verify.
- 13/12: unhooked `dash.xex` XAM imports → recompiled XAM, `XamGetSystemVersion` = 13604 (was 0) → `xam_recompile.md`; ✓ bench, ✓ Deck 13/12 (Kinect, profile creation). A/B `DASH_XAM_IMPORTS=hle`.
- ⚠ Deck Kinect on a bad USB port: undetected, or all 3 devices flapping (`USB : … débranché`), black box, no tilt, green LED blinking → change port first.
- ✓ Deck 13/12: new profile in Storage without restart. Trials Fusion relink failed (stale `pkg-config` path, fixed → `jeux.md`); full-game licence not yet seen.
- 13/12 Trials: sign-in now handed to launched games (Deck check pending); float resolve fixed but race still white; title profile settings now saved (title-loaded broadcast, all title-mode games; Deck check pending) → `jeux.md`.
- 13/12 « XAM natif » ✓ bench 10/10, Deck ✗: `dash.xex` imports → recompiled XAM (notifications, pads, content/storage/library, achievements; HLE left: network, launch), pad rumble wired → `xam_recompile.md`. Deck to check: Storage, Game Library, Play Game, profile delete, achievements.
- 13/12 fixed ✓ bench, Deck to verify: profile delete, « Customize » (avatar choice), game names in Storage, Switch profile → menu (`xam_recompile.md`).
- 14/12 ✓ bench, Deck ✗: package manager → XAM; first use as on console by default (dashboard tour ✓ end to end, Kinect OOBE shown w/ sensor, « Wave » step ✗ verified) → `xam_recompile.md`. Stuck on Deck: `DASH_FIRSTUSE=0`.
- Top open: gesture → Hub ✓ replay 5/12 (`kinect.md` CAUSE 10), Deck to verify; profile of lone pad 2 missing from hub; « signed out » toast missing. Rest → `PLAN.md`. 17559: Clock crash w/ time-zone names (`technique.md` Versions).

## ⚠ Major traps (full list: `banc.md`)

- `REX_EXPORT_STUB` doesn't write outputs, r3 = success → stack leftovers: grep `STUB` in log. Wrong prototype worse (`XamLoaderGetDvdTrayState`).
- Keys = Dashboard mapping (Enter=A, P=Start, Tab=Back): try another key before concluding freeze.
- `dash.log` ≠ stdout (`[ngpu]` = stderr), cumulative (keep from last `dash starting`); ask for the FILE.
- ✗ `pgrep -f`/`pkill -f` → `pkill -9 -x dash`/PID. 1 dash only (~2 GB arena, keys to wrong window).
- `banc.py start --data D` MODIFIES D: pass a copy of `work/banc/refs/2.0.13604.0/donnees`.
- Fresh worktree: submodules + `assets/` (copies/hardlinks, external symlink refused) = `tools/xd worktree`.
- `dashboards/*/generated/**` regenerated: durable fix in `common/src`, `native_gpu`, `runtime/`.
- « DLL XEX not found: …Guide.AvatarMiniCreator.xex » = assets not imported.
- Lavapipe freezes on some transitions; RADV+Xvfb loses surface → bench = lavapipe, rest = Deck.

## Next session: Kinect on real sensor / Deck

Skeleton chain ✓ on replay (`rec4`/`rec5`/`rec6`): CAUSES 1-11, fixes, variables → `kinect.md` "Black view", "Variables". ⚠ Menu = light NUI `40000332`; full tracking = FIRSTUSE `4000011B`.
Open (order):
1. Wave → Hub ✓ replay; Deck 10/12 (`6bcedc09`, log `221820`): 9.0 skeleton frames/s, tracking 100 %, wave stroke adapted 3 → 2 frames, player engaged (`XamNuiHudSetEngagedTrackingID` called by recompiled XAM, engaged 0 → 2: first time on Deck; 5/12 never). Hub opening by wave: ask user. Target ≤ 11 ms/buffer still unmeasured on Deck (`DASH_NGPU_DIAG=1`, line `[nui] cadence`).
2. Tuner: angle ✓, image ✓ bench 11/12 (HUD window coords, Tuner shaders NGPU, `SHADER_VERSION` 5), Deck ?; tracking test: player detected when rec6 tracks (out of range 16 s / 30 s), then « Not enough light »: PsCam 35 now applied (sensor ✗ tested → Deck; replay model) but invalid AE frames remain (`sub_9E6CA378` ?), "Picture" pane white → `kinect.md`.
3. Kinect Sign in: profile list ✓ bench 11/12 (`bbfb4b20`, HUD clear per resolved EDRAM surface). Side handles/hand cursor empty on bench = XUI opacity 0, rendering correct (`11043b95`); ? appear only with tracked hand (bench: 0 % tracked during Sign in). Deck to test: open Sign in standing in front of sensor, hand raised → handles/cursor, profile pick, `EnrollForSignIn` → `kinect.md`.
4. OOBE FIRSTUSE: keys ✓ bench 11/12 (Continue disabled until 3 random avatars load: `XeKeysGetConsoleID` zeros = local avatar w/o XUID → fix lr-guarded); A → Network → Internet Connection. Avatars ✓ (BeginTiling clear). Kinect steps ✓ bench (NuiTroubleshooter.lex → NuiFirstUse "First, stand up" → Tuner → "Wave"); open: wave on real sensor (Deck), `dash.firstuse.xex` ∉ OOBE (Welcome slot, Hub Full) → `kinect.md` "OOBE".
5. Deck feedback 6/12 (KA recompiled every launch, Hub tiles, audio calibration) → `PLAN.md`; read Deck log before any hypothesis.
6. 14/12 (`wt-kinect30`): audio calibration fixed (navigation flag was duplicated in `libdash_xam`); 10 more modules; buffers 14.2 → 11.4 ms. ✗ 30 skeletons/s (bench 22.5/s at 45 Hz) → GPU-side resolve reads (`kinect.md` CAUSE 11). ✗ Deck 60 fps under Kinect load (41 seen in log `212757`), unmeasured here.
7. Hand cursor: bench shows only the resting icon (Guide, home); raised-hand cursor not reproduced, no recording has that gesture → ask `DASH_KINECT_RECORD=<dir> DASH_KINECT_RECORD_N=1800`.
8. Mic: frames reach XAM normally in Deck logs 14/12; voice was off part of the evening (XConfig 7/0x000C=4) → retest, log line `crêtes`.


Sensor: `kinect_probe calib`; factory console (default), player 2-3 m full body, arms apart → `[nui] trame de squelettes`; Deck: rebuilt AppImage.
User decisions: `dashboards/2.0.13604.0/avatar/generated/` (95 translated MS files versioned since `6561058`); forge archive `xenondash-sdk`.
