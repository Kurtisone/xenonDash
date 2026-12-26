# Resume

## State (2026-12-25)

- AppImage `out/appimage/XenonDash-Kinect.AppImage` (main checkout, `tools/xd appimage`). Deck report: `AppImage --diag`, logs `~/.local/share/xenondash/logs/`, summary `tools/xd log f`, checklist `AppImage --checklist` → `tools/xd deck-report`.
- Always-on logs: `[gel]` (`dash.xex` wait loop), `[nui] trame de squelettes` (6 states, on change + every 60 s).
- Single repo, runtime in `runtime/` (independent fork, `NOTICE`); `2.0.13604.0` = only Kinect version (avatar editor in `avatar/`).
- Open: gesture → Hub (✓ replay, `kinect_skeleton.md` CAUSE 10); profile of lone pad 2 missing from hub; rest → `PLAN.md`.

## Deck to verify (bench ✓, Deck ✗; new AppImage)

Once after update: shaders regenerated, installed games recompiled, network settings reset (`xam_swap_reseau.md`).
- Runtime waits (no 1 ms polling: freeze, sound, CPU) → `technique.md` « Kernel and HLE »; Dashboard fence thread (`ngpu_core.md`).
- Signed in, SD card in: language change + return from Trials HD (crash at relaunch, fixed 24/12, `xam_recompile.md` « Loading »).
- Games: Crackdown, Trials HD (world was black), Kinect Adventures! with a real player (`jeux_generique.md`, `jeux_ka.md`); if « NO STORAGE DEVICE » read `[stockage]`; sign-in handed to titles + title settings saved; 1st Play of a disc image; full-game licence.
- Kinect: skeleton tracking, picture after a USB drop, Kinect ID (enrolment, recognition, hand presses), Tuner « Head not detected » (`kinect_skeleton.md` CAUSE 17), hand cursor in the Kinect Guide (`kinect_ui.md`), line `[kinect] latence` + user's « precision/latency not always right » (26/12, `kinect_skeleton.md` « Joints and latency »).
- Dashboard: Region, 1st language change (→ restart, accounts kept), window mode kept at next launch, `Turn off console`, Display modes (`xam_services.md` « Display »), Guide button closes the Guide, F6 (library rescan), profile/save deletion, Gamerscore glyph, frame rate of Guide/boxes, avatar shadows.
- Recompiled-XAM paths (Storage, Game Library, Play Game, profile Customize/Switch, achievements, game names), package manager + first use (stuck: `DASH_FIRSTUSE=0`), post-sign-in freeze (`XamIsUIActive`), Vulkan present bounded wait (Wayland). ✗ HLE A/B switch left (25/12): compare with the previous AppImage.

## ⚠ Major traps (full list: `banc.md`)

- `RT_EXPORT_STUB` doesn't write outputs, r3 = success → stack leftovers: grep `STUB` in log. Wrong prototype worse (`XamLoaderGetDvdTrayState`).
- Keys = Dashboard mapping (Enter=A, P=Start, Tab=Back): try another key before concluding freeze.
- `dash.log` ≠ stdout (`[ngpu]` = stderr), cumulative (keep from last `dash starting`); ask for the FILE.
- ✗ `pgrep -f`/`pkill -f` → `xd clean` or PID (✗ `pkill -x dash`: kills other sessions' Dashboards). 1 dash only (~2 GB arena, keys to wrong window).
- `banc.py start --data D` MODIFIES D: pass a copy of `work/banc/refs/2.0.13604.0/donnees`.
- Fresh worktree: submodules + `assets/` (copies/hardlinks, external symlink refused) = `tools/xd worktree`.
- `dashboards/*/generated/**` regenerated: durable fix in `common/src`, `native_gpu`, `runtime/`.
- « DLL XEX not found: …Guide.AvatarMiniCreator.xex » = assets not imported.
- Deck Kinect on a bad USB port: undetected, or all 3 devices flapping (`USB : … débranché`), black box, no tilt, green LED blinking → change port first.
- Lavapipe freezes on some transitions; RADV+Xvfb loses surface → bench = lavapipe, rest = Deck.

## Next session: Kinect on real sensor / Deck

Skeleton chain ✓ on replay (`rec4`/`rec5`/`rec6`), CAUSES, variables → `kinect_skeleton.md` « Black view », `kinect.md` « Variables ». ⚠ Menu = light NUI `40000332`; full tracking = FIRSTUSE `4000011B`. Read the Deck log before any hypothesis.
Open (order):
1. Wave → Hub: ask user. Target ≤ 11 ms/buffer unmeasured on Deck (line `[nui] calcul des tampons`, always on; bench 26/12: 7.4).
2. Tuner (Deck 15/12, not working right): « Head not detected », Picture pane white, thumbnail black with 2 hand dots, no Guide hand cursor → `kinect.md`, `kinect_ui.md`.
3. Kinect Sign in in front of the sensor, hand raised → handles/cursor, profile pick, `EnrollForSignIn` → `kinect_ui.md`.
4. OOBE: wave on real sensor → `kinect_ui.md` « OOBE ».
5. Hand cursor: bench shows only the resting icon; raised hand exists in recordings (rec5 images ~300, 1080, 1790; rec6 240-480), cursor ✗ judged on them; wave → ask `DASH_KINECT_RECORD=<dir> DASH_KINECT_RECORD_N=1800`.
6. Mic: frames reach XAM in Deck logs 14/12; voice off part of the evening (XConfig 7/0x000C=4) → retest, log line `crêtes`.

## Deck validation checklist (✓ date = last verified on Deck; ✗ = never)

| item | state |
|---|---|
| Audio: mics + « Xbox » voice | ✓ 15/12 (xenondash-20261215-183706-318609.log) |
| Audio calibration | ✗ 15/12 failed (user), cause ? |
| Skeleton cadence | ✗ 15/12 Deck max 21.8/s (`182732`), 14.3/s (`183706`), tracking 100 %; bench 30.0 only w/o vsync (`NOWSI=120`; 22.5/s at 45 Hz): NUI frame = 1 per present(s) → Deck rate tied to fps (?); session `181805`: 0 frames/s, 0 % tracked 9 min (Tuner « Head not detected », Picture white) |
| Wave → Hub | ✓ 15/12 (xenondash-20261215-183706-318609.log) |
| Tuner / Sign in / OOBE wave | Tuner ✗ 15/12 (reachable, not working right; `183706`), Sign in ✓ 15/12 (user), OOBE ✗ not tested |
| AppImage post-sign-in, Kinect Tuner settings, USB ACL | ✗ (Desktop + Game Mode) |
| Avatar editor | ✗ |
| Kinect ID: tile by hand, face enrolment, recognition at sign-in | ✗ |
| Games: KA no recompile every launch (AppRun `wait_builds`) | ✗ |

Sensor: `kinect_probe calib`; factory console (default), player 2-3 m full body, arms apart → `[nui] trame de squelettes`; Deck: rebuilt AppImage.
User decisions: history keeps `dashboards/2.0.13604.0/avatar/generated/` (versioned `ecf8f69`, untracked 15/12; purge = force-push); forge archive `xenondash-sdk`.
