# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). State, Deck validation → `docs/REPRISE.md`.
Open items only: done → delete (git keeps it).

## Decisions

- Runtime: own `runtime/` (independent fork of ReXGlue since 18/12, no upstream tracking, `NOTICE`); XAM recompiled if full `xam.xex`, else HLE (6770).
- Every XAM export served by recompiled `xam.xex` (6770 excepted: ✗ full `xam.xex`); every `xboxkrnl` export implemented (✗ invented return value). Stubs never reached stay `STUB`; HLE XAM files kept (6770/17559 run on them).
- Native GPU (`ngpu_core`); game w/o native rendering = refused; Xenia/`xenos` = oracle.
- Optical drive empty and silent; games via `~/XenonDash/Games`.
- 17/12: XAM resident in 1 process (title swap), ✗ one process per title.
- GPL-3.0; recompiled binaries = personal use, never published.

## To-Do Kinect 13604 (priority)

- Games: Trials Evolution `STOP` at launch (`jeux_fusion.md`, needs its image); Trials Fusion leftovers (`jeux_fusion.md`); Crackdown; real ISO/GOD (`jeux.md`).
- Games in the XAM process (lib per title + facade profile, title handles closed; `xam_swap_reseau.md` « Title swap »). Precondition: 1 game end-to-end in bench (`e2e_jeux.sh` reads the old log path, needs an AppImage).
- Trials HD, later (user, Deck 26/12): time + fault counter vanish now and then; « pixelated » shadow at times; flames/smoke offset. Track times lost at next launch = console offline behaviour (`jeux_generique.md`); keeping them = new feature (local leaderboards), user's call.
- Trials HD with a screen resolution other than 1280x720 (user, Deck 26/12): water-like mirrored band at the bottom of the screen. Cause ? (not reproduced; ? internal render scale, `ngpu_core.md` « Internal resolution »).
- Recompile time (user, 26/12): ccache in the AppImage since 27/12 (`jeux.md`), ✗ measured on Deck (first build after that version = full; gain from the next one).
- Achievement texts do not follow the console language (user 27/12; `xam_services.md` « Achievement language »): host rewrite of GPD strings from the title's SPA = departs from console, writes the profile → user's call.
- Avatar: branches `0x920E7EC0`/`0x92231D1C`, Family Settings.
- UI: frozen box text (`xam_recompile.md` « Open »).
- Media: disc sources, real drive `\Device\CdRom0`.
- Resolutions: ✗ true 32:9 (wider field of view, per program).

## Postponed

P3 Blades (partial); 6770 on recompiled XAM (full `xam.xex` to find); 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); 9199 NXE port. Ideas from upstream: suspended POSIX thread tokens (d48a36c4 + `SuspendIf`), disc image/overlay mounts.

## Risks

Dashboard C++ exceptions fatal (✗ `RtlUnwind`); runtime stubs to audit; game recompilation time/disk.
