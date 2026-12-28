# Kinect Adventures! (4D5308ED)

Unreal Engine 3 (5860, game package « Springfield »), Scaleform UI, CRI Mana videos (`.usm`), own linked NUI (XDK 11775.3), LTCG. Generic build (`games/_generic/`), XAM in process. Tracking causes 13-17 → `kinect_skeleton.md`; matcher, codegen → `jeux_generique.md`.

## Rendering facts (`games/_generic/native/front.cpp`, roles in `tools/d3d_signatures/references.toml`)

- Devices: display `409DBC80`; recording only (no Swap) `40A45E80`, `41FD6C80`.
- `DrawIndexedVertices` lost its base vertex argument (LTCG) → layout read in the prologue (`d3d_match.py`), constant of the profile; else 3 vertices per mesh.
- `D3DRESOLVE_EXPONENTBIAS`: UE3 scene resolved at 2^-3 → applied to color resolves (else image 8x too bright).
- Null pixel shader = depth-only draw (UE3 prepass), no color written.
- `GpuLoadVertexShaderConstantF4` (`82C36328`, `LOAD_ALU_CONSTANT`): bones read from memory by the GPU, device shadow not written → copied to the shadow at the call, last write wins.
- Occlusion queries (`query_front.cpp`, 28/12): bounds recorded among the draws, 1 Vulkan query per draw, answer = one 32-bit store in end pass A once the GPU has finished the frame. Draw not emitted / no draw / no Swap → « visible » (unanswered → UE3 stops animating the skeleton after 1 s: avatar frozen). Awaited before Swap: visible after 100 ms, immediate after 3 in a row. `XD_OCCLUSION=0` = always visible. Rallyball: 380 000 answers, 3 % hidden, 13.6 ms latency, FPS 75.3 vs 75.7 without. ✗ exercised: render-target scale, tiled titles, PM4 (Trials Fusion unchanged).
- VS samplers: avatars read a per-bone colour texture (fetch constant 16) → `ngpu_core.md` « VTF ».
- Normals/tangents = `k_8_8_8_8` unsigned **integer** (num_format 1), shader does `/127.5 - 1`, 4th byte = binormal sign → `SPEC_CONSTANT_BYTE_NORMAL`. Read as 0..1: all normals (-1 -1 -1) = dark balls, wrong light everywhere.
- Instanced foliage: vfetch index computed in `r0` (`r0.w` instance, `r0.z` mesh vertex; `c10` = 1/vertices, `c11` = vertices) → `vertex_index.h`. Read as vertex inputs: black fans over the river. ~160 of 2330 VS use such an index.
- Depth read as float: scene `k_24_8_FLOAT` 1280x720, shadow maps `k_24_8` 512x512, value in `.x`. Projected shadow: PS `2813891E5D0F8D8C`, lit if map depth > pixel depth. Read from the RGBA8 copy: `.x` = stencil → dark box around the raft.
- Distortion (splashes, heat): half size at EDRAM `658`, or full size **over the scene** at `2D0` in 8_8_8_8 without clear, stencil = touched pixels, then PS `590ADD8D` copies them back in raw 2_10_10_10 and the scene goes on as 7e3 → `edram_color_bits`. Without: black frame while the splash lasts.
- Colour textures: signs `3F` = gamma on x, y, z; shaders work in linear light, last pass applies the 1/2.2 power → `ngpu_core.md` « Texture sign 3 ».
- Meshes with one UV set: other TEXCOORDs read the same words → `convertOnce` (banner « JUMP TO START » transposed, scrambled crates and rocks before).
- UE3 effect shaders in containers without constant table → `scan_shaders.py` `bare_container` (150 missing at first play before).
- Missing texts: texture watch lost (`xmemory.cpp`: page protection + watch now under one lock).
- NUI under `XD_PM4=1` (not KA's path; ✓ 29/12 RADV, replay `rec6:280`: player 83-91 %, D3D 85-87 %): buffers still replayed by `nui_front.cpp` at `RunCommandBufferAsync` (PM4 renderer never reads NUI resolves back, renders after the callback); their segments skipped by the PM4 reader (`XdFrontNuiSegment`, `ExecuteIndirectBuffer`), else second execution writes over results (`14215000`). Start state = recording device (`40A45E80`, most resolves): `XdFrontOnCall` must count resolves under PM4 too; without → main device `409DBC80`, other fetch constants, classification buffer `40A2CF50` wrong from copy 1 (depth, forest bit-identical), `IS ANYBODY THERE?`. ? 30 skeleton calls/s vs 120 (`XdFrontNuiWhilePacing` = D3D Swap only). ⚠ skipped segment addresses kept for the session: memory reused for another indirect buffer would be skipped too (`?` never seen).

## Videos: frame lost by CRI Mana

Decoder (`82F54BC0`, role `CriMvDecodeFrame` `82F55B50`): +60 queue, +80 reference frame; queue heads +16+4*id (0 free, 1 to show, 2 shown but still reference, 3 reference not shown). `82F547B8`/`82F54580` compare with the reference then store, no lock: reference changed in between → frame stuck in list 2, no free buffer, video stops (introduction frozen on `FIG. 8`, 2 starts of 39). → `cri_front.cpp`: before each decode, list 2 frames that are no longer the reference → free list; log `[video] image de reference perdue par la bibliotheque CRI`. Proof: window widened by 20 ms = frozen at 1st logo without, complete with.

## Player, screens

- `SpringfieldPlayerManager`: 2 feeds of 264 B at +148 (+4 player, +8 tracking id, +16 state: 0 Lost 1 Waiting (`JOIN IN`) 2 Spectator 3 Calibrating 4 Attached 5 Secondary 7 PlaySpaceWarning; +48/+52/+56 x/y/z histories); tick `82B6BBE8`, state `82B743F8`. Person created only if the measured speeds stay < 1 → any NaN = never.
- Game copy of the skeleton frame `83AD1C90`, filter `82A55830`.
- Hover buttons (24/12, formula 25/12): progress floats `83A385C4` (left) / `83A385C8` (right), 0→1, chain `sub_82A55118` → `82A55830` → `82A66D88`(f1=dt) → `82A68F98` → `82A6A100`; nominal hold 1.0 s (`XHoldSelectTimeButton`). Step on a new skeleton = NUI timestamp delta, minus the game-dt prediction made between skeletons (model ≈ 33 ms − predicted dt at 30 Hz; uncapped predicts 22-25, measured 29 `?`; why predicted time adds no progress `?`). Skeleton switched to 30 Hz in the running game (✗ real sensor): cap 30 → 1.2 s, 60 → 2.0 s, none (~125 FPS) → 1.1 s. Bench replay 7.5/s: none (~93 FPS) → 4.7 s, 60 → 7.75 s, 30 → never.
- Default cap 30 (25/12): KA's own rate (interval 2, `ngpu_core.md` « Frame cap »). Looped replay, hold at cap 30 = 1.0 / 2.8 / 3.2 s / never at 30 / 20 / 18 / ≤15 skeletons/s (cap 60: 1.6 / 2.2 / ✗ / 3.9 s). Real sensor `?` (✗ Deck; host timestamps count received frames, so frames the game skips give 66 ms deltas). Hover failing → game option 60 or none. `parcours.toml` forces no cap (bench 7.5/s). ⚠ `parcours.toml` `main:…,5` lowers the hand too early at render scale 2 or capped at 60 → `vers:` fails.
- Hand cursor `83A385D8/DC` (left x,y), `83A385E4/E8` (right), [-1,1], y up. Pad: only X/Y act on the hand buttons.
- Introduction = `Adventures101.usm` → `StartCalibration` (`SpringfieldCalibration2D`) → activities. Rallyball = `MiniPong.*` (`PongBall.Tick`; contact = native physics; `MiniPongPawn.AuthBallPawnHit` ends the service).

## Bench results (RADV Renoir under `tools/radv.py`, steered sensor, 23/12)

- 5 activities played to the end by random arm/body moves (captures looked at): Rallyball (76, silver), Reflex Ridge (173, silver; results → CONTINUE by hand → next level loads and starts), River Rush (12, bronze), 20,000 Leaks (54, bronze), Space Pop (127). Adventures: intro video + 1st challenge starts.
- FPS: Rallyball 68-72 (49-60 before `StatClock` and recycled frame buffers, `jeux_generique.md`); measured before them only: Space Pop, Reflex Ridge 49-60; 20,000 Leaks 47-49; River Rush ~43.
- Rallyball: own avatar fades to nothing near the screen centre (feet opaque, thighs/head half) = smooth gradient, game's own fade `?` (✗ compared with a console).
- Menus: render thread at 100 % of a core = UE3's own idle loop `sub_82488698` (rereads its command ring `83A305B0` and the time, `sub_831AC500` = `mftb`), without `db16cyc` → untouched by `rt_spin_wait` (`jeux_generique.md` « Active waits »; menus 216 / 217 % CPU, 91 FPS both ways). ⚠ bench under extreme load (8 busy loops + a build): skeleton lost, « Is anybody there? » → `vers:` stops with the screen reached. ✗ fixed: would need a hook of this function.
- Sound (23/12, menus + Rallyball, 6 min recorded): continuous, no clipping, 3 gaps of 21 ms. Startup video chopped = bench compositor (`banc.md`), not the game.
- Skeletons seen by the game: 16-20 new/s in levels (River Rush 13.5 before `split_draws`), 28 with nobody tracked. ✗ real sensor, ✗ Deck.
- Storage: `XamShowNuiDeviceSelectorUI` (ord. 1136) answers device 1 at once. ~2 sessions in 40: « NO STORAGE DEVICE » box, YES fails again; cause ? → log `[stockage]` (arguments, return, result, extended error).

## UE3 in memory (reading objects/scripts)

- UObject: +4 index, +8 flags, +0x28 Outer, +0x2C/+0x30 name (index, number), +0x34 Class, +0x38 archetype. UStruct words from +56: [2] super, [5] bytecode, [6] size. UProperty: array dim +64, element size +68, offset +84, bool mask +104. UFunction: native index +112. State frame (+0x18): object +20, node +44.
- Names: entries `{index<<1, next, ASCII}` in 64 KB pools (1st `40AD0000`), no pointer table found. Script pointers = 8 B.
