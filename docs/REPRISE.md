# Resume

## State (2026-12-24)

- 24/12 runtime waits sleep until signaled (no 1 ms polling): bench, Dashboard and Crackdown on RADV ✓ → `technique.md` « Kernel and HLE ». Next: Deck ✗ (freeze, sound, CPU). Same day: Dashboard fence thread 100 µs → 1 ms + publish at kick (`ngpu_core.md`), same Deck session.
- 24/12 Dashboard relaunched with a signed-in account (language/region change, return from a game) crashed ~2 s after start (Deck 23-24/12, 3/3): title started before XAM created its heap, loader held by the SD card scan → fixed, bench ✓ → `xam_recompile.md` « Loading ». Next: new AppImage, Deck: language change + return from Trials HD, signed in, SD card in.
- 23/12 Gamerscore glyph ✓ bench (Guide, achievement list; in-game Guide `?`, Deck ✗) → `xam_services.md` « Fonts ». `menus` refs redone 24/12 with the new XAM typeface (10/10).
- 23/12 Deck: Trials HD 3D world black (runtime-compiled shaders) → translated in game, `jeux_generique.md`; bench RADV ✓ fresh build, Deck ✗. Window title = `XenonDash` (runtime version/build type: log only).
- 23/12 generic recompiler: Crackdown, Trials HD, Kinect Adventures! play without a recipe → `jeux_generique.md`; active waits (`db16cyc`) release their core; provided/zeroed kernel variables unblock XAM's task dispatcher in every title (`technique.md` « Kernel and HLE »). Bench: `xd jeu <jeu> construit|lance|joue vers:…|image|trace|profil`; several sessions at once OK (`banc.md`). ✗ Deck: none of the three since.
- 23/12 Kinect ID (Hub tile) recompiled, bench ✓ up to the pose game → `xam_recompile.md` « Kinect ID ». Next: new AppImage, Deck (enrolment, recognition, hand presses).
- 23/12 Kinect Adventures! ✓ playable end to end on bench with a steered player: 5 activities, rendering fixed (gamma textures, UV sets, normals, instanced foliage, projected shadow, distortion, video freeze, player lost for good) → `jeux_ka.md`. Next: new AppImage, Deck with a real player (installed KA rebuilds itself: translator + renderer changed); read `[stockage]` if « NO STORAGE DEVICE » appears; Tuner « Head not detected » to retry (floor plane NaN fixed, `kinect_skeleton.md` CAUSE 17).
- 22/12 general review (translator, runtime, tools, Dashboard layer). ⚠ AppImage of 20/12 = no skeleton tracking (`kinect_skeleton.md` CAUSE 12, fixed, bench ✓) → new AppImage needed. ✗ Deck: skeleton tracking, Region, 1st language change (→ restart, accounts kept), Guide button closes the Guide, F6 (library rescan, `bind_rescan_games`), Kinect picture after a USB drop, account restore after editor/game (no more 4 s sleep), avatar shadows + Kinect frame of the menu (`cexec`, co-issue: `xenosrecomp/ORIGIN.md` 0018), Guide/box frame rate, game pacing (queue wake-up), 1st Play of a disc image (extraction = build step), profile/save deletion (now real, `xam_services.md`). Update side effects, once: shaders regenerated (`SHADER_VERSION` 6), installed games recompiled, network settings reset (`xam_swap_reseau.md`).
- 18/12: `runtime/` = independent fork (origin: `NOTICE`), fully renamed (namespace `runtime::`, sub-ns `exec`, macros `RT_*`, `RUNTIME_*` options, `bin/runtime`, `libruntime`; CMake `runtime::cli` tool / `runtime::runtime` lib); Linux x86-64 + Vulkan only (D3D12, Windows/macOS/Android code, moltenvk/vulkan-loader removed), Tracy OFF default. ⚠ generated code / stage from before the rename is stale: `tools/xd build` regenerates; old `out/runtime` fingerprints invalid.
- AppImage `out/appimage/XenonDash-Kinect.AppImage` (main checkout, `tools/xd appimage`; native, XAM + avatar editor recompiled); validated Deck 27/11, later fixes dated → `historique/reprise-2026-12.md`.
- Deck to verify 18/12 (bench ✓): Display page host-detected (`xam_services.md` « Display »: list = DRM modes of the screen, AV pack DVI, `Screen Format` only in 4:3 SD); log line `[vd] modes de l'écran hôte retenus`; gamescope may list only the panel mode (800x1280 portrait → swapped). Yes/No box of mode change ignores bench keys (cause ?).
- 19/12 Display: native = first DRM mode (5120x1440 was dropped vs 3840x2160), 20 modes (whitelist trick), shape modes 4:3/16:10/16:9/21:9/32:9 (bench ✓ 14 modes scroll). ✓ window mode = Display row `Window Mode` (ex Reference Levels, `technique.md` « Window mode »); ✓ user-confirmed 19/12 (desktop): switch to windowed, other language, `Turn off console` (`HalPowerDownToBackgroundMode`); fixed 19/12 (Deck logs): mode not kept at next launch (`dash.toml` read-only mount → `fenetre.txt`), language change not applied to main menu/Guide (→ Dashboard restart), Turn off console freeze after exclusive fullscreen (→ exit hook) — ✗ re-test on Deck. ✓ 22/12 `Region` (row `Locale`, cause: kernel word `8E038614`, `xam_services.md`): ✗ re-test on Deck. F11 stays.
- Deck to verify (bench ✓, Deck ✗): recompiled-XAM paths (Storage, Game Library, Play Game, profile delete/Customize/Switch, achievements, game names), package manager + first use (stuck: `DASH_FIRSTUSE=0`), post-sign-in freeze (`XamIsUIActive`, `DASH_UIACTIVE_SCENES=1` = old criterion), Vulkan present bounded wait (Wayland), AppRun `wait_builds` (KA rebuilt every launch), Trials: sign-in handed to titles + title profile settings saved (`jeux.md`); race ✓ rendered 16/12 on lavapipe + RADV (5 causes in `renderer.cpp`, `jeux_generique.md`), Deck ✗, full-game licence unseen. A/B `DASH_XAM_IMPORTS=hle`.
- 16/12: XAM `.xttp` fonts fix of update 13604 applied (`DASH_BLDR_FLAGS`, `xam_services.md`); theme picker lists only Xbox 360 (DashPack not mounted); import: zip as source unzipped (Python `zipfile` fallback), XEX2/PE check before shaders; `tools/xd radv` bench (`banc.md`).
- Always-on logs: `[gel]` (`dash.xex` wait loop); `[nui] trame de squelettes` (6 states, on change + every 60 s). Deck: `~/.local/share/xenondash/logs/`, report `AppImage --diag`; summary `tools/xd log f`; checklist `AppImage --checklist` → `tools/xd deck-report`.
- Native Kinect served (host driver, kernel HLE, `dashnui` 30 fps, Kinect Guide, Hub, Tuner recompiled) → `kinect.md` (index) and `kinect_*.md`. Kinect Adventures!: intro+copyright → `jeux.md`. Deck (glibc, libstdc++, sysroot, ACL) → `technique.md`.
- Single repo, runtime in `runtime/` (✗ SDK submodule, `sdk/`, `XD_SDK`). UIs: Blades 1888-6770, NXE 7357-9199 (✗ ported), Kinect 12611-13604, Metro 14699-17559. `2.0.13604.0` = only Kinect version (avatar editor in `avatar/`) (`main.cpp`: `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`).
- ⚠ Deck Kinect on a bad USB port: undetected, or all 3 devices flapping (`USB : … débranché`), black box, no tilt, green LED blinking → change port first.
- Top open: gesture → Hub ✓ replay 5/12 (`kinect_skeleton.md` CAUSE 10), Deck to verify; profile of lone pad 2 missing from hub; « signed out » toast: probably by design (`xam_recompile.md` « Open »). Rest → `PLAN.md`. 17559: Clock crash w/ time-zone names (`technique.md` Versions).

## ⚠ Major traps (full list: `banc.md`)

- `RT_EXPORT_STUB` doesn't write outputs, r3 = success → stack leftovers: grep `STUB` in log. Wrong prototype worse (`XamLoaderGetDvdTrayState`).
- Keys = Dashboard mapping (Enter=A, P=Start, Tab=Back): try another key before concluding freeze.
- `dash.log` ≠ stdout (`[ngpu]` = stderr), cumulative (keep from last `dash starting`); ask for the FILE.
- ✗ `pgrep -f`/`pkill -f` → `xd clean` or PID (✗ `pkill -x dash`: kills other sessions' Dashboards). 1 dash only (~2 GB arena, keys to wrong window).
- `banc.py start --data D` MODIFIES D: pass a copy of `work/banc/refs/2.0.13604.0/donnees`.
- Fresh worktree: submodules + `assets/` (copies/hardlinks, external symlink refused) = `tools/xd worktree`.
- `dashboards/*/generated/**` regenerated: durable fix in `common/src`, `native_gpu`, `runtime/`.
- « DLL XEX not found: …Guide.AvatarMiniCreator.xex » = assets not imported.
- Lavapipe freezes on some transitions; RADV+Xvfb loses surface → bench = lavapipe, rest = Deck.

## Next session: Kinect on real sensor / Deck

Skeleton chain ✓ on replay (`rec4`/`rec5`/`rec6`): CAUSES 1-12, fixes, variables → `kinect_skeleton.md` "Black view", `kinect.md` "Variables". ⚠ Menu = light NUI `40000332`; full tracking = FIRSTUSE `4000011B`.
Open (order):
1. Wave → Hub ✓ replay; Deck 10/12 (`34f6d090`, log `221820`): 9.0 skeleton frames/s, tracking 100 %, wave stroke adapted 3 → 2 frames, player engaged (`XamNuiHudSetEngagedTrackingID` called by recompiled XAM, engaged 0 → 2: first time on Deck; 5/12 never). Hub opening by wave: ask user. Target ≤ 11 ms/buffer still unmeasured on Deck (`DASH_NGPU_DIAG=1`, line `[nui] cadence`).
2. Tuner: angle ✓, ⚠ Deck 15/12 (user, AppImage 18:16, log ✗ yet): tracking calibration « Head not detected », Picture pane fully white; home thumbnail black with 2 white dots (hands tracked); Guide hand cursor absent; `--no-fullscreen --checklist` = checklist ignored (AppRun stopped at first unknown arg) and `--checklist` alone recorded nothing (record block sat in the avatar branch): both fixed in `tools/appimage/AppRun` 15/12, ✓ built AppImage 18/12 (`xd radv --appimage`, `banc.md`), Deck ✗; `[ngpu] ERREUR plan de coupe utilisateur non aligne sur les axes : ignore` ×3 in both Deck logs (`front_profile.cpp`, non-axis clip plane dropped) ? link to white Picture unmeasured; `DASH_NGPU_DIAG=1` now logs each oblique plane (`[ngpu] plan oblique : dessin N vs ps masque cntl | pI (a b c d)`, ≤ 12; built 18/12): ✗ none seen on bench Welcome/OOBE Kinect tutorial (rec6), real Tuner (Hub → Settings → Kinect Tuner) not reached yet → read the line in the next Deck log before any clip fix; image ✓ bench 11/12 (HUD window coords, Tuner shaders NGPU, `SHADER_VERSION` 5), Deck ?; tracking test: player detected when rec6 tracks (out of range 16 s / 30 s), then « Not enough light »: PsCam 35 now applied (sensor ✗ tested → Deck; replay model) but invalid AE frames remain (`sub_9E6CA378` ?), "Picture" pane white → `kinect_ui.md`.
3. Kinect Sign in: profile list ✓ bench 11/12 (`637c3d4f`, HUD clear per resolved EDRAM surface). Side handles/hand cursor empty on bench = XUI opacity 0, rendering correct (`829b057c`); ? appear only with tracked hand (bench: 0 % tracked during Sign in). Deck to test: open Sign in standing in front of sensor, hand raised → handles/cursor, profile pick, `EnrollForSignIn` → `kinect_ui.md`.
4. OOBE FIRSTUSE: keys ✓ bench 11/12 (Continue disabled until 3 random avatars load: `XeKeysGetConsoleID` zeros = local avatar w/o XUID → fix lr-guarded); A → Network → Internet Connection. Avatars ✓ (BeginTiling clear). Kinect steps ✓ bench (NuiTroubleshooter.lex → NuiFirstUse "First, stand up" → Tuner → "Wave"); open: wave on real sensor (Deck), `dash.firstuse.xex` ∉ OOBE (Welcome slot, Hub Full) → `kinect_ui.md` "OOBE".
5. Deck feedback 6/12 (KA recompiled every launch, Hub tiles, audio calibration) → `PLAN.md`; read Deck log before any hypothesis.
6. 14/12 (`wt-kinect30`): audio calibration fixed (navigation flag was duplicated in `libdash_xam`); 10 more modules; buffers 14.2 → 11.4 ms. ✓ 30.0 skeletons/s on bench 15/12 (8.2 ms/buffer, `NOWSI=120`; 22.5/s at 45 Hz) → `kinect_skeleton.md`; Deck ?. ✗ Deck 60 fps under Kinect load (41 seen in log `212757`), unmeasured here.
7. Hand cursor: bench shows only the resting icon (Guide, home); raised hand exists in recordings (rec5 images ~300, 1080, 1790; rec6 240-480), cursor in the Dashboard ✗ judged on them; wave → ask `DASH_KINECT_RECORD=<dir> DASH_KINECT_RECORD_N=1800`.
8. Mic: frames reach XAM normally in Deck logs 14/12; voice was off part of the evening (XConfig 7/0x000C=4) → retest, log line `crêtes`.
9. ✓ 24/12 Deck log warnings (build `575ebfca`) fixed or lowered to debug; `dash.privacyui.xex` ∉ assets nor update 13604 → refused cleanly. Oblique user clip planes ✓ (`ngpu_core.md`, Clip). Deck check: new AppImage, warnings in log, Hub opening.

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
