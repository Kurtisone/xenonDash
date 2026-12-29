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

- Per-game « Mods » entry (user, 29/12; design ✗ decided): third item of the Game page next to `Play Game` / `Delete Game` (`jeux.md` « Game options »; the X box is full, 3 buttons max), fetching per-title 60 fps / ultrawide / etc. from online sources. Proposed: declarative patches only (address → value, keyed title id + XEX hash), applied to the image before codegen (`?`) → game rebuild; ✗ downloaded code. Source `xenia-canary/game-patches` (TOML): ✗ license stated (fetch on demand, never bundle); Crackdown has no 60 fps / ultrawide there (its 60 fps = C++ hooks + physics fixes, `gitlab.com/pacific-city-recompiled/crackdown-recomp`, BSD-3, same XEX).
- Games: Trials Evolution launch `STOP` fixed (`9568036e`, bench 29/12: main menu), ✗ Deck retest (`jeux_fusion.md`); Trials Fusion leftovers (`jeux_fusion.md`); real ISO/GOD (`jeux.md`).
- « Any game » runtime, ranked (28/12, static audit of 5 games): secondary XEX/DLL not recompiled (`XexLoadImage` returns success without code; Fusion `UplayBrowser.xex`); VMX edge cases (max/min NaN, `vrefp`/`fres` exact instead of estimates, `vscr_sat`); file info classes, title updates never applied (`default.xexp`), multi-disc; XMA decoder paths unreviewed. ✗ Audited: memory manager, title input, network, XMV/WMV, DPC/priorities. ✗ Deck: exceptions, waits, v3 build.
- Crackdown (user, Deck 27/12): picture not right (? viewport, user's guess); large fps drop on leaving the Agency. Log, last window before quit: 21.6 img/s (30 before), 174 frames > 50 ms, 95 pipelines compiled in 1.9 s, swapchain 2560x1358 (1280x720 at start). Cause ?. ? picture = render-scale bug fixed 27/12 (same window size above 720p); hangar identical before/after at 1440p, ✗ streets. 28/12 bench: 2 rendering causes fixed (tile normals, interpolator link: `ngpu_core.md`); ✗ Deck check of picture and fps.
- Games in the XAM process (lib per title + facade profile, title handles closed; `xam_swap_reseau.md` « Title swap »). Precondition: 1 game end-to-end in bench (`e2e_jeux.sh` reads the old log path, needs an AppImage).
- Trials HD (user, Deck 26/12): time + fault counter vanish now and then (✗ reproduced, `jeux_generique.md`). ✗ Deck check of 27/12 fixes: mirrored band + flames/smoke offset above 1280x720; smoke/flames/electricity through geometry (+ GPU cost); « pixelated » shadow at times (? = same dark tiles; if still there: try `DASH_NGPU_DATAGRID=1`, `ngpu_core.md`); checkerboard at Ski Jump crash (fixed 27/12, `jeux_generique.md`). Track times lost at next launch = console offline behaviour (`jeux_generique.md`); keeping them = new feature (local leaderboards), user's call.
- Game rendering, `ngpu_core` (27/12): ✗ Deck check of alpha test function, texture LOD / gradients / point filter (ORIGIN 0029-0030), sampler border colour + min level, slope depth bias above 720p (bench: Trials HD and Crackdown unchanged at 720p, both only use « alpha test >= »). ✗ Deck: KA player detection (CAUSE 19), occlusion queries (`jeux_ka.md`), Crackdown fluidity.
- « Any game » rendering, ranked (28/12, games × visibility / effort):
  1. ✗ Not worth it (29/12, 437 `[ngpu] cadence` windows of user logs): 1895 pipelines = 11.2 s total, almost all in 5 first-run windows (max 129 in 1.9 s); later runs < 1 ms (`VkPipelineCache`), 100-400 ms frames occur with 0 compiled → persistent prewarm list useless.
  2. Vertex input: ✗ `exp_adjust` on 8/10/16-bit formats (counted `vertex exp_adjust`), integer 10_11_11/11_11_10, `format 0` fetch (VS 9EE6BE1181237E3F, slot 95, stride 0; 1 POSITION + 1 TEXCOORD0 per run, every title; ? drawn before D3D patched the microcode); formats added 28/12 (Crackdown `usage 5.0 format 7 integer`) ✗ seen in a game; texture formats 0/1/13/21/39-48/62/63.
  3. Resolves to cube face / mip / 3D slice (D3D path): key = address only today; ✗ exercised by the 4 bench games (needs a racing game).
  4. MSAA 2x = 1 sample; primitives 7 and 0x10-0x16, patches (0 draws so far), flat shading (`ngpu_core.md`: sense of `param_shade`).
  5. Present through CPU (~5 % of the renderer thread): blit to swapchain.
  6. PM4 path (28/12, generic fallback): Fusion + forced Trials HD ✓; ✗ occlusion seen in a game; ✗ Deck; ✗ NUI results written back before interrupts (`?`).
  Not a blocker (measured, 12 535 shaders): translator fetch ops; D3D matcher leave-one-out 162/180 roles, 0 wrong.
- CPU memory traffic of native rendering (generic front; count per caller by `LD_PRELOAD`): after block-wise state snapshots (29/12, `memcpy`+`memmove`+`memset` per frame: Trials HD bike choice 59 → 30 MB, Crackdown hangar 82 → 49), left: command-buffer replay copies the 13 KB state per replay (Crackdown ≈12 MB/frame, `XdFrontReplayCommandBuffer`), 2 full-frame CPU copies per present (renderer readback → job vector → Vulkan staging; removing the 1st needs a mapped-slot handshake between the two Vulkan devices), `Renderer::Draw` struct zeroing (3.8 KB/draw), `ExportBefore` page copies. ✗ worth it: guest CRT as host code (memcpy < 1 % of samples), flush mode across labels (same-value `ldmxcsr` ≈ free on Zen 2).
- Recompile time (user, 26/12): ccache in the AppImage since 27/12 (`jeux.md`), gain ✗ measured on Deck. 27/12, first builds with ccache: Trials HD 4.4 min, Trials Evolution 4.5 (13:00-13:10), Crackdown 3.9 (13:25). Before ccache, sensor running: Trials HD 3.5 min (12:28), Kinect Adventures 8.5 (12:09).
- Family Settings: ✗ verified that ratings / Family Timer restrict anything; ? library games ignore them (`dash_launch.cpp` reads no rating).
- UI: frozen box text (`xam_recompile.md` « Open »).
- Media: disc sources, real drive `\Device\CdRom0`.
- Resolutions: ✗ true 32:9 (wider field of view, per program).

## Postponed

P3 Blades (partial); 6770 on recompiled XAM (full `xam.xex` to find); 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); 9199 NXE port. Ideas from upstream: suspended POSIX thread tokens (d48a36c4 + `SuspendIf`), disc image/overlay mounts.

## Risks

memory faults / divisions inside guest `__try` not caught; runtime stubs left (`Io*`, `ObIsTitleObject`: need an I/O manager; unknown semantics stay STUB); game recompilation time/disk.
