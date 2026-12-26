# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). State, Deck validation → `docs/REPRISE.md`.

## Decisions

- Runtime: own `runtime/` (independent fork of ReXGlue since 18/12, no upstream tracking, `NOTICE`); XAM recompiled if full `xam.xex`, else HLE (6770).
- Native GPU (`ngpu_core`); game w/o native rendering = refused; Xenia/`xenos` = oracle.
- Optical drive empty and silent (simulation removed); games via `~/XenonDash/Games`.
- 17/12: XAM resident in 1 process (title swap), ✗ one process per title.
- GPL-3.0; recompiled binaries = personal use, never published.

## To-Do Kinect 13604 (priority)

- Games: Trials Evolution `STOP` at launch (`jeux_fusion.md`, needs its image); Trials Fusion leftovers (`jeux_fusion.md`); Crackdown; real ISO/GOD (`jeux.md`).
- Trials HD, later (user, Deck 26/12): time + fault counter vanish now and then; « pixelated » shadow at times; flames/smoke offset. Track times lost at next launch = console offline behaviour (`jeux_generique.md`); keeping them = new feature (local leaderboards), user's call.
- Game build disk use (user, 26/12): per game ≈ 0.75 GB+ (`project/{generated,out}` 0.5-0.7 GB, kept by decision); shared libs ✓ (`jeux.md`, Deck to verify).
- Recompile time (user, 26/12): incremental = 2-3 files; full rebuild when a header of the recompiled code's PCH changes (66 `runtime/` headers, incl. `kernel_state.h`, `hook.h`; 6 of 14 header commits since 19/12; KA Deck 8.5 min). Lean PCH ✓ (23 headers, same object, 2 of 14; desktop: Dashboard, Fusion, Trials HD build), Deck 26/12 (`2a6253cf`): Trials HD 3.6 min, Trials Evolution 4.7 min; KA ✗ rebuilt since. ✗ ccache in the AppImage.
- Kinect Hub: hand press on tiles (`kinect_ui.md`); hand-controlled avatar editor + missing tiles (`REPRISE.md` item 8).
- Achievements: hub button (`xam_recompile.md` « Open »); ✗ `XN_` notifications.
- Avatar: branches `0x920E7EC0`/`0x92231D1C`, Family Settings.
- UI: frozen box text (`xam_recompile.md` « Open »).
- Media: disc sources, real drive `\Device\CdRom0`.
- Resolutions: ✗ true 32:9 (wider field of view, per program).

## Full recompiled XAM + full HLE kernel

Goal: every XAM export served by recompiled `xam.xex`; every `xboxkrnl` export implemented (✗ invented return value); XAM resident for games. Out of scope: 6770 (✗ full `xam.xex`).
- P-A, P-B, P-C ✓ 25/12 on bench: per-export counters, 0 stub touched, 0 HLE XAM call (`xam_swap_reseau.md` « Coverage »). Stubs never reached stay `STUB`; HLE XAM files kept (6770/17559 run on them).
- P-D XAM resident: ✓ 25/12 editor in process by default (`xam_swap_reseau.md` « Title swap »). ✗ games in process (lib per title + facade profile, title handles closed). Precondition: 1 game end-to-end in bench (`e2e_jeux.sh` reads the old log path, needs an AppImage).

## Postponed

P3 Blades (partial); 6770 on recompiled XAM (full `xam.xex` to find); 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); 9199 NXE port. Ideas from upstream: suspended POSIX thread tokens (d48a36c4 + `SuspendIf`), disc image/overlay mounts.

## Risks

Dashboard C++ exceptions fatal (✗ `RtlUnwind`); runtime stubs to audit; game recompilation time/disk.
