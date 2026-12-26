# Resume

Open items only: done → delete (git keeps it).

## State (2026-12-26)

- AppImage `out/appimage/XenonDash-Kinect.AppImage` (main checkout, `tools/xd appimage`). Deck: `AppImage --diag`, logs `~/.local/share/xenondash/logs/`, `tools/xd log f`; `AppImage --checklist` → `tools/xd deck-report`.
- Always-on logs: `[gel]` (`dash.xex` wait loop), `[nui] trame de squelettes` (6 states, on change + every 60 s).
- ✗ Deck sensor log since `2a6253cf` (26/12 user report: wave, Kinect Guide hand cursor work).

## Open: Kinect on real sensor / Deck

Read the Deck log before any hypothesis. Skeleton → `kinect_skeleton.md` « Black view », `kinect.md` « Variables ». ⚠ Menu = light NUI `40000332`; full tracking = FIRSTUSE `4000011B`. Other work → `PLAN.md`.

1. NUI cost, `[nui] calcul des tampons` (target ≤ 11; bench 7.4), Deck 26/12 window means: during a game build 28-46 ms (max 183); KA in game median 16.6 ms (10 windows just after its build). Game build in background: skeletons 9/s, image age 114 ms (after: 24/s, 48 ms) → likely « precision/latency not always right » (?, `kinect_skeleton.md` « Joints and latency »).
2. Tuner (Deck 15/12): thumbnail black with 2 hand dots → `kinect.md`, `kinect_ui.md`. Deck 26/12 (build `1feb3713`): AE still 32×; next log: « image couleur » lines + Tuner screen.
3. Kinect Sign in, hand raised → handles/cursor, profile pick, `EnrollForSignIn`; OOBE wave → `kinect_ui.md`.
4. Voice: 13604 has no French (4 locales only, `kinect_voice.md` « Speech locale »): French console → ✗ speech. Deck test: English + US/Canada/UK. French UI + English commands (override `sub_9241BC68`) = user decision.
5. `[gel]` 6-8 s after a UI module closes = false positive (Deck 26/12: session goes on after each) → tighten the detector. Dashboard presents/s 60 → 31 during KA build, still 31 after it (cause ?).
6. Profile of lone pad 2 missing from hub.
7. Kinect Hub (user, Deck 26/12): hand press on tiles (`kinect_ui.md`); avatar tile opens the pad editor, hand-controlled one expected (? Kinect mode not passed to the editor, unread); tiles missing (which: not stated; signed-out hiding → `kinect_ui.md`).

To verify on Deck (bench ✓). Once after update: shaders regenerated, games recompiled, network settings reset (`xam_swap_reseau.md`).
- Runtime waits (freeze, sound, CPU; `technique.md` « Kernel and HLE »), Dashboard fence thread (`ngpu_core.md`).
- Runtime 26/12 (`technique.md` « Kernel and HLE »): pad response and pad hotplug (SDL loop now polls every 4 ms), Guide button, game sound (voices, end of a stream), launch and return from a game, game fluidity (fence every 1 ms), CPU/battery.
- Games: Crackdown, KA with player (`jeux_generique.md`, `jeux_ka.md`), KA rebuild time (lean PCH), shared libs between games (`jeux.md`); « NO STORAGE DEVICE » → `[stockage]`; sign-in handed to titles, title settings saved, 1st Play of a disc image.
- Window mode followed by a game (Fullscreen chosen → game fullscreen; ✗ bench); Deck + USB pad: Deck silent until pressed (needs the game recompiled, new runtime).
- Kinect: Tuner white picture / « Head not detected » (CAUSE 18), picture after a USB drop.
- Dashboard: Guide button closes Guide, F6 (library rescan), profile/save deletion, Gamerscore glyph, Guide/boxes frame rate, avatar shadows, Media, resolutions.
- Recompiled-XAM paths (✗ HLE switch: compare with previous AppImage): Storage, Game Library, profile Customize/Switch, achievements, game names, package manager + first use (stuck: `DASH_FIRSTUSE=0`), post-sign-in freeze (`XamIsUIActive`), launch data after Guide Kinect Tuner, network start; Vulkan present bounded wait (Wayland).

## Deck validation checklist (✓ date = last verified on Deck; ✗ = never)

| item | state |
|---|---|
| Audio: mics + « Xbox » voice | ✗ 26/12 (cause known, `kinect_voice.md`; retry); ✓ 15/12 |
| Audio calibration | ✗ 15/12 failed (user), cause ? |
| Skeleton cadence | ✗ 26/12 13/s (11:36) then 23/s (13:49, `1feb3713`) at 100 % tracked, ~60 presents/s; 25/12 26/s once (`205532`); NUI frame = 1 per present(s) (?) |
| Wave → Hub | ✓ 26/12 (user) |
| Tuner / Sign in / OOBE wave | Tuner ✗ 15/12 (reachable, not working right), Sign in ✓ 15/12 (user), OOBE ✗ not tested |
| AppImage post-sign-in, Kinect Tuner settings, USB ACL | ✗ (Desktop + Game Mode) |
| Avatar editor | pad editor ✓ 26/12 (user); from Kinect Hub ✗ (wrong editor, item 7) |
| Kinect ID: tile by hand, face enrolment, recognition at sign-in | ✗ |
| Games: KA no recompile every launch (AppRun `wait_builds`) | ✓ 26/12 (user: 2nd launch) |

## ⚠ Traps → `banc.md`

- `dashboards/*/generated/**` regenerated: durable fix in `common/src`, `native_gpu`, `runtime/`.

User decisions: history keeps `dashboards/2.0.13604.0/avatar/generated/` (versioned `ecf8f69`, untracked 15/12; purge = force-push); forge archive `xenondash-sdk`.
