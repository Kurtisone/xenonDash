# Resume

## State (2026-12-26)

- AppImage `out/appimage/XenonDash-Kinect.AppImage` (main checkout, `tools/xd appimage`). Deck: `AppImage --diag`, logs `~/.local/share/xenondash/logs/`, `tools/xd log f`; `AppImage --checklist` → `tools/xd deck-report`.
- Always-on logs: `[gel]` (`dash.xex` wait loop), `[nui] trame de squelettes` (6 states, on change + every 60 s).
- Runtime `runtime/` (independent fork, `NOTICE`); `2.0.13604.0` = only Kinect version (avatar editor in `avatar/`).
- Deck 26/12 (build `351d4273`): 0 errors, 0 `STUB`; KA real sensor at 30 fps, exit 0; Trials HD 25/12 ~59 fps, exit 0 (picture ✗ judged).

## Open: Kinect on real sensor / Deck

Read the Deck log before any hypothesis. Skeleton chain ✓ on replay (`rec4`/`rec5`/`rec6`) → `kinect_skeleton.md` « Black view », `kinect.md` « Variables ». ⚠ Menu = light NUI `40000332`; full tracking = FIRSTUSE `4000011B`. Other work → `PLAN.md`.

1. NUI cost: `[nui] calcul des tampons` median 17.5 ms Dashboard, 17.8 KA (target ≤ 11; bench 7.4). Game build in background: skeletons 9/s, image age 114 ms (after: 24/s, 48 ms) → likely « precision/latency not always right » (?, `kinect_skeleton.md` « Joints and latency »).
2. Tuner: Picture white / « Head not detected » → CAUSE 18 fixed (26/12, replay; `kinect_skeleton.md`), Deck ✗. Still open (Deck 15/12): thumbnail black with 2 hand dots, no Guide hand cursor → `kinect.md`, `kinect_ui.md`. Deck 26/12 (build `1feb3713`): AE still 32×; next log: « image couleur » lines + Tuner screen.
3. Kinect Sign in, hand raised → handles/cursor, profile pick, `EnrollForSignIn`; OOBE wave → `kinect_ui.md`.
4. Hand cursor: raised hand in recordings (rec5 images ~300, 1080, 1790; rec6 240-480), cursor ✗ judged on them; wave → ask `DASH_KINECT_RECORD=<dir> DASH_KINECT_RECORD_N=1800`.
5. Voice: 13604 has no French (4 locales only, `kinect_voice.md` « Speech locale »): French console → ✗ speech. Deck test: English + US/Canada/UK. French UI + English commands (override `sub_9241BC68`) = user decision.
6. 26/12: `[gel]` fires while presents go on (false positive ?); Dashboard stays 30 presents/s after the build ends (cause ?).
7. Profile of lone pad 2 missing from hub.

To verify on Deck (bench ✓). Once after update: shaders regenerated, games recompiled (KA 8.5 min ✓ 26/12), network settings reset (`xam_swap_reseau.md`).
- Runtime waits (freeze, sound, CPU; `technique.md` « Kernel and HLE »), Dashboard fence thread (`ngpu_core.md`).
- Signed in, SD card in: language change + return from Trials HD (`xam_recompile.md` « Loading »).
- Games: Crackdown, Trials HD world (was black), KA with player (`jeux_generique.md`, `jeux_ka.md`); « NO STORAGE DEVICE » → `[stockage]`; sign-in handed to titles, title settings saved, 1st Play of a disc image, full-game licence.
- Kinect: picture after a USB drop, hand cursor in Kinect Guide.
- Dashboard: Region, 1st language change (→ restart, accounts kept), window mode kept, `Turn off console`, Display modes (`xam_services.md` « Display »), Guide button closes Guide, F6 (library rescan), profile/save deletion, Gamerscore glyph, Guide/boxes frame rate, avatar shadows, Media, resolutions.
- Recompiled-XAM paths (✗ HLE switch: compare with previous AppImage): Storage, Game Library, Play Game, profile Customize/Switch, achievements, game names, package manager + first use (stuck: `DASH_FIRSTUSE=0`), post-sign-in freeze (`XamIsUIActive`), launch data after Guide Kinect Tuner, `XamContentOpenFile` NUIPACK with sensor, network start; Vulkan present bounded wait (Wayland).

## Deck validation checklist (✓ date = last verified on Deck; ✗ = never)

| item | state |
|---|---|
| Audio: mics + « Xbox » voice | ✓ 15/12 (xenondash-20261215-183706-318609.log) |
| Audio calibration | ✗ 15/12 failed (user), cause ? |
| Skeleton cadence | ✗ 26/12 13/s at 100 % tracked (1 sample, 58 presents/s); 25/12 26/s once (`205532`); NUI frame = 1 per present(s) (?) |
| Wave → Hub | ✓ 15/12 (xenondash-20261215-183706-318609.log) |
| Tuner / Sign in / OOBE wave | Tuner ✗ 15/12 (reachable, not working right), Sign in ✓ 15/12 (user), OOBE ✗ not tested |
| AppImage post-sign-in, Kinect Tuner settings, USB ACL | ✗ (Desktop + Game Mode) |
| Avatar editor | ✗ (opened + returned 25/12 on old build, separate process) |
| Kinect ID: tile by hand, face enrolment, recognition at sign-in | ✗ |
| Games: KA no recompile every launch (AppRun `wait_builds`) | ✗ 26/12 1 launch from cache after build, 2nd not seen |

## ⚠ Traps → `banc.md`

- `dashboards/*/generated/**` regenerated: durable fix in `common/src`, `native_gpu`, `runtime/`.

User decisions: history keeps `dashboards/2.0.13604.0/avatar/generated/` (versioned `ecf8f69`, untracked 15/12; purge = force-push); forge archive `xenondash-sdk`.
