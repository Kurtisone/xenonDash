# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). State, Deck validation → `docs/REPRISE.md`.
Open items only: done → delete (git keeps it).

## Decisions

- Runtime: own `runtime/` (independent fork of ReXGlue since 18/12, no upstream tracking, `NOTICE`); XAM recompiled if full `xam.xex`, else HLE (6770).
- Every XAM export served by recompiled `xam.xex` (6770 excepted: ✗ full `xam.xex`); every `xboxkrnl` export implemented (✗ invented return value). Stubs never reached stay `STUB`; HLE XAM files kept (6770/17559 run on them).
- Native GPU (`ngpu_core`); Xenia/`xenos` = oracle.
- 28/12 (user): PM4 = native HLE of the GPU boundary, like kernel/XAM; D3D match only picks D3D hooks vs PM4, ✗ game refused.
- Optical drive empty and silent; games via `~/XenonDash/Games`.
- 17/12: XAM resident in 1 process (title swap), ✗ one process per title.
- GPL-3.0; recompiled binaries = personal use, never published.

## To-Do Kinect 13604 (priority)

- Games: Trials Evolution `STOP` at launch (still Deck 27/12; `jeux_fusion.md`, needs its image from the Deck); Trials Fusion leftovers (`jeux_fusion.md`); real ISO/GOD (`jeux.md`).
- « Any game » runtime, ranked (28/12, static audit of 5 games): secondary XEX/DLL not recompiled (`XexLoadImage` returns success without code; Fusion `UplayBrowser.xex`); VMX edge cases (max/min NaN, `vrefp`/`fres` exact instead of estimates, `vscr_sat`); file info classes, title updates never applied (`default.xexp`), multi-disc; XMA decoder paths unreviewed. ✗ Audited: memory manager, title input, network, XMV/WMV, DPC/priorities. ✗ Deck: exceptions, waits, v3 build.
- Crackdown (user, Deck 27/12): picture not right (? viewport, user's guess); large fps drop on leaving the Agency. Log, last window before quit: 21.6 img/s (30 before), 174 frames > 50 ms, 95 pipelines compiled in 1.9 s, swapchain 2560x1358 (1280x720 at start). Cause ?. ? picture = render-scale bug fixed 27/12 (same window size above 720p); hangar identical before/after at 1440p, ✗ streets. 28/12 bench: 2 rendering causes fixed (tile normals, interpolator link: `ngpu_core.md`); ✗ Deck check of picture and fps.
- Games in the XAM process (lib per title + facade profile, title handles closed; `xam_swap_reseau.md` « Title swap »). Precondition: 1 game end-to-end in bench (`e2e_jeux.sh` reads the old log path, needs an AppImage).
- Trials HD (user, Deck 26/12): time + fault counter vanish now and then (✗ reproduced, `jeux_generique.md`). ✗ Deck check of 27/12 fixes: mirrored band + flames/smoke offset above 1280x720; smoke/flames/electricity through geometry (+ GPU cost); « pixelated » shadow at times (? = same dark tiles; if still there: try `DASH_NGPU_DATAGRID=1`, `ngpu_core.md`); checkerboard at Ski Jump crash (fixed 27/12, `jeux_generique.md`). Track times lost at next launch = console offline behaviour (`jeux_generique.md`); keeping them = new feature (local leaderboards), user's call.
- Game rendering, `ngpu_core` (27/12): ✗ Deck check of alpha test function, texture LOD / gradients / point filter (ORIGIN 0029-0030), sampler border colour + min level, slope depth bias above 720p (bench: Trials HD and Crackdown unchanged at 720p, both only use « alpha test >= »). ✗ Alpha-to-mask. ✗ Deck: KA player detection (CAUSE 19), occlusion queries (`jeux_ka.md`), Crackdown fluidity.
- « Any game » rendering, ranked (28/12, games × visibility / effort):
  1. First-use pipeline creation synchronous inside `Draw`: per-title persistent pipeline list, prewarmed on worker threads (Fossilize possible, not needed).
  2. Vertex formats outside the table (2_10_10_10 / 11_11_10 only as normals; usage missing from `USAGE_LOCATIONS` = shader refused; Crackdown `usage 5.0 format 7 integer`) and absent texture formats (CTX1, 6_5_5, 8_A, 8_B, YUV 11/12, 10_11_11, 11_11_10, 32_32_32F, compressed 3D/stacked → black); decoders: Xenia BSD-3.
  3. Resolves to cube face / mip / 3D slice (D3D path): key = address only today; ✗ exercised by the 4 bench games (needs a racing game).
  4. Alpha to mask ignored, MSAA 2x = 1 sample; blend factors 14/15, primitives 7/12/14, indexed rectangles, patches (0 draws so far); point sprites 1 pixel.
  5. Present through CPU (~5 % of the renderer thread): blit to swapchain.
  6. PM4 path (28/12, generic fallback): ✗ measured on a game other than Fusion; ✗ Deck; ✗ NUI results written back before interrupts (`?`); Vulkan validation of forced `XD_PM4=1` on D3D games.
  Not a blocker (measured, 12 535 shaders): translator fetch ops; D3D matcher leave-one-out 162/180 roles, 0 wrong.
- Recompile time (user, 26/12): ccache in the AppImage since 27/12 (`jeux.md`), gain ✗ measured on Deck. 27/12, first builds with ccache: Trials HD 4.4 min, Trials Evolution 4.5 (13:00-13:10), Crackdown 3.9 (13:25). Before ccache, sensor running: Trials HD 3.5 min (12:28), Kinect Adventures 8.5 (12:09).
- Family Settings: ✗ verified that ratings / Family Timer restrict anything; ? library games ignore them (`dash_launch.cpp` reads no rating).
- UI: frozen box text (`xam_recompile.md` « Open »).
- Media: disc sources, real drive `\Device\CdRom0`.
- Resolutions: ✗ true 32:9 (wider field of view, per program).

## Postponed

P3 Blades (partial); 6770 on recompiled XAM (full `xam.xex` to find); 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); 9199 NXE port. Ideas from upstream: suspended POSIX thread tokens (d48a36c4 + `SuspendIf`), disc image/overlay mounts.

## Risks

memory faults / divisions inside guest `__try` not caught; runtime stubs left (`Io*`, `ObIsTitleObject`: need an I/O manager; unknown semantics stay STUB); game recompilation time/disk.
