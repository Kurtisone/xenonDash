# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). State → `docs/REPRISE.md`.

## Decisions

- Runtime: own `runtime/` (independent fork of ReXGlue since 18/12, no upstream tracking, `NOTICE`); XAM recompiled if full `xam.xex`, else HLE (6770).
- Native GPU (`ngpu_core`); game w/o native rendering = refused; Xenia/`xenos` = oracle.
- Optical drive empty and silent (simulation removed); games via `~/XenonDash/Games`.
- 17/12: XAM resident in 1 process (title swap), ✗ one process per title.
- GPL-3.0; recompiled binaries = personal use, never published.

## To-Do Kinect 13604 (priority)

- Deck validation (skeleton, calibrations, sign-in, avatar, Kinect ID, games) → `REPRISE.md` « Deck validation checklist ».
- Games: real sensor on KA; Deck recompiles every launch (`jeux.md`); Trials Fusion leftovers (`jeux_fusion.md`); Crackdown; real ISO/GOD (`jeux.md`).
- Kinect Hub: hand press on tiles (`kinect_ui.md`).
- Achievements: hub button (`xam_recompile.md` « Open »); ✗ `XN_` notifications.
- Avatar: branches `0x920E7EC0`/`0x92231D1C`, Family Settings, profile of lone pad 2.
- UI: frozen box text (`xam_recompile.md` « Open »).
- Media: Deck ✗; disc sources, real drive `\Device\CdRom0`.
- Resolutions: Deck ✗; ✗ true 32:9 (wider field of view, per program).

## Full recompiled XAM + full HLE kernel

Goal: every XAM export served by recompiled `xam.xex`; every `xboxkrnl` export implemented (✗ invented return value); XAM resident for games. Out of scope: 6770 (✗ full `xam.xex`). Done parts → `xam_swap_reseau.md`.
- P-A ✓ 25/12: per-export counters, Dashboard suites + 5 games measured.
- P-B ✓ 25/12 on bench: 0 stub touched (`xam_swap_reseau.md` « Coverage »). Stubs never reached stay `STUB`.
- P-C ✓ 25/12: 0 HLE XAM call on Dashboard/games, `=hle` switches removed, Skate on the generic recipe (no per-game code). HLE XAM files kept: 6770/17559 run on them. ✗ Deck (launch data after Guide Kinect Tuner, `XamContentOpenFile` NUIPACK with sensor, network start).
- P-D XAM resident: ✓ 25/12 editor in process by default (`xam_swap_reseau.md` « Title swap »). ✗ games in process (lib per title + facade profile, title handles closed). Precondition: 1 game end-to-end in bench (`e2e_jeux.sh` reads the old log path, needs an AppImage).

## Postponed

P3 Blades (partial); 6770 on recompiled XAM (full `xam.xex` to find); 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); 9199 NXE port. Ideas from upstream: suspended POSIX thread tokens (d48a36c4 + `SuspendIf`), disc image/overlay mounts.

## Risks

Dashboard C++ exceptions fatal (✗ `RtlUnwind`); runtime stubs to audit; game recompilation time/disk.
