# Native rendering: `ngpu_core`, D3D facades, shaders

D3D level, ✗ PM4/emulation: XDK D3D functions (statically linked) → host code → Vulkan. `xenos` = oracle (`DASH_NGPU_DISABLE=1 --gpu_plugin=xenos` in native build; build `-DDASH_NATIVE_GPU=OFF` for versions having the option). Consumers: 13604 (main, native by default), 6770, Skate.

## Architecture

```
dash.xex D3D → d3d_trace.cpp (remplace alias faible sub_X ; __imp__sub_X=original) → ngpu_hook_X (façade) → DrawCall/ClearCall/ResolveCall + ombre device
 → ngpu_core (Renderer, plume/Vulkan) → image A2B10G10R10 (1 image de retard) → présentation
xam.xex D3D 2099 → src_xam_d3d/ + hud_front.cpp → 2e instance ngpu_core → 852x480 superposé
```
- `app.h` empties `config.gpu_plugin` → runtime detached (SDL window), runtime unmodified.
- Profile `NGPU_PROFILE` (default 6770; 13604 via CMakeLists): `profiles/{dash6770,dash13604,hud_xam13604}.h` (`NGP_*`).
- Null GPU: thread publishes "consumed" (`*(dev+fence_ptr)`), vblank thread 60 Hz → guest handler. `CreateDevice` original. Attach waits `fence_ptr`≠0. Published by the wait hooks, by the kick hook (profiles with `NGP_Kick`) and, as a net for unhooked reads, by the thread every 1 ms (`DASH_NGPU_FENCE_US`; 100 = old). 24/12, idle menu on RADV, 100 → 1000 µs: 11 240 → 6 110 wakeups/s, 60.0 images/s both, CPU total 49 → 48 % of a core (within noise); ✗ Deck. Games (`games/_generic/native/null_gpu.cpp`, Skate) still 100 µs.
- Synchronous under lock (core not thread-safe); shadow copied each call, core has no D3D state.
- Addresses for new version: `d3d_match.py` + manual validation.
- Trace: `d3d6770_entries.inc` (3281), `d3d13604_entries.inc` (1492), `avatar13604_entries.inc`; `DASH_D3D_TRACE`, `DASH_D3D_SEQ=n`, `DASH_D3D_FIND{SHADER,DECL}`.

```
ngpu_core/ CMakeLists (ngpu_core STATIC + plume ; NGPU_BUILD_REPLAY ; volk renommé ngpu_vk*) ; THIRD_PARTY.md
  src/ renderer (EDRAM, resolves, détuilage, buffers, pipelines, bindless) ; xenos_decode.h ; shader_provider.h ; profile.h ; device (Core) ; device_layout.h ; shaders/ (tools/d3d/compile_native_shaders.sh)
  profiles/skate1/ (référence, non compilé sauf profile.h + cache) ; third_party/plume ; tools/{replay (.sk1c, jamais exécuté), d3d/capture.py}
native_gpu/src/ front_profile.cpp (13604) front6770.cpp (NGPU_CORE=ON) hud_front.cpp null_gpu.cpp hooks_frame.cpp guest_tex vk_backend (SDL) dash_guide_front.cpp pm4_diag.cpp d3d_trace.cpp ; profiles/{dash13604,avatar13604}.h ; hooks_draw.cpp+vk_backend = ancien 6770 (NGPU_CORE=OFF)
```

## Core API

```cpp
native_gpu::Core core; core.Initialize(physical, container_lookup, watcher, profile, &err);
core.shaders().AddFile(key,"x.spv"); // |AddBlob ; key=XXH3-64 microcode (XENOS_RECOMP_MICROCODE_KEY)
auto& r=core.renderer(); r.BeginFrame(); r.Clear(c); r.Draw(d); r.Resolve(rc); r.EndFrame(front_addr);
// r.presented() WaitIdle() SetRenderScale SetWidth SetGammaRamp LoadPipelineCache ReadResolved
```
- Canonical shadow (`xenos::DeviceState`, BE): fetch `+480` (32×24), VS const `+780`, PS `+1780`, bool `+2780/+2790`, registers `+10368`(2000) `+10444`(2100) `+10528`(2180) `+10548`(2200) `+10596`(2280) `+10680`(2300) `+10832`(2380).
- `DrawCall`: VS/PS keys, Xenos prim {1,2,3,4,6,13}, VS physical part patched by D3D (vfetch), `indices_address`|`inline_indices`, `inline_vertices`, `has_scissor/scissor`, `color_targets` (MRT: 1 = `RB_COLOR_INFO` only, 0 = from `RB_COLOR_MASK` + PS outputs, generic games), `window_coords_vte` (VTE bits 0-3 clear = window coordinates).
- `Resolve`: dest `RB_COPY_DEST_BASE/PITCH` (2319/231A). Cropped resolve (avatar grids): rect multiple of 32 overflowing pitch without dest point → 32x32 tiles from `(y/32)*pitch/32+x/32` (base+n*1000), standalone image of rect size.
- D3D XDK 2.0.8276 `Resolve` with a tile-aligned dest point: `RB_COPY_DEST_BASE` already advanced to that tile (+ tiled offset), pitch height reduced by point.y, point still in the call. `front.cpp` checks reg - offset == texture base (physical) → `ResolveCall::dest_base_offset/rows`. Before: Trials HD shadow atlas 512×1536 (3 cascades, point y 0/512/1024) kept only cascade 0 → far shadows missing.
- A resolved texture stands for its address only until the game writes that memory again: `Resolve` sets `resolved_size` (32x32 tiles, `ResolveDestBits`) + `watch_stamp`; next fetch of a dirty one reads guest memory. ⚠ Both were never set before 14/12: stale icon served as glyph atlas (avatar editor, `1B234000` 128×128 8888 → 256×256 `k_8`; path My Features → Hairstyles → back ×2 → My Style).
- Loop constants: PS `i16..31` `SharedConstants.pixelLoops` (+1312), VS `i0..15` `vertexLoops` (+3168): count = low byte; ⚠ start/step ignored, nested loop overwrites outer `aL`. Booleans: `SharedConstants.booleans` = VS `b0-15` | PS `b0-15` << 16 (was 8 + 8), read by `cexec` and named booleans.
- `ShaderProvider`: `Map` (files) | `Static` (games: compiled `shader_cache.cpp`). `PhysicalWriteWatcher` (protected pages). `Profile`: `interface_/corner_vertex_shaders`, `scene_pitch_min/max` (empty for Dashboard), `msaa_grid` (PM4 4x MSAA surface = sample grid; true only in `games/_generic`, ✗ Dashboard/dashnui → `kinect_skeleton.md` CAUSE 12).
- ⚠ Draw pipeline cache key = XXH3 of raw `RenderGraphicsPipelineDesc` bytes → desc storage zeroed before construction (padding = stack garbage → new pipeline per draw, +18 MB/s with avatar on screen; fixed 12/12: My Xbox stable 623 MB, was > 3 GB after 3 min).

## Internal resolution (24/12)

- Scale = `runtime::ui::RenderScale()`: cvar `render_scale` (%, env `RT_RENDER_SCALE`), else chosen display mode `min(w/1280, h/720)` (`present_mode_size`, `xam_services.md` « Display »); steps of 0.25, 1..3; none chosen / ≤ 1280x720 → 1 (surface keys identical to before).
- Applies to surfaces of pitch in `Profile::scene_pitch_min..max` (1024..1280) before each `BeginFrame`: Dashboard 13604 (`front_profile.cpp`), games (range written by `tools/recipe_profiles.py`, was empty = never scaled; per-game cvar `native_gpu_render_scale` removed; `recipe_rev` includes `recipe_profiles.py`). Unscaled: smaller passes, PM4 front draws (`honor_vte`: dashnui skeleton), XAM HUD core (852x480, composite upscales), 6770 facades.
- Present: `presented()` = scaled front buffer → `VkPresentPacked` grows the image buffer (was cropped to 1280x720) → swapchain; Wayland (no `currentExtent`) swapchain = window pixel size (was 1280x720 stretched). CPU copy cost grows with area. 25/12: `VkPresentPacked` = memcpy only, A2B10G10R10 → RGBA8 by a GPU blit (was a CPU loop): CPU send `envoi_ms` 1.5..1.9 → 0.3..0.7 ms (720p), 6.0 → 1.8..2.9 ms (1440p), 60 FPS both, captures identical (RADV desktop, Dashboard; ✗ Deck). KA uncapped 720p: 1.0..1.2 → 0.4 ms, but fence wait `barriere_ms` 1.3 → 3.2 (cause ?), 98..101 → 102 FPS.
- Games launched by the Dashboard get the mode by env `RT_PRESENT_MODE_SIZE` (`dash_launch.cpp` `LaunchGame`: a game has its own `xconfig.toml`). Guest readbacks of a scaled surface (`_generic` `ReadBack*Resolve`): 1 sample per guest pixel.
- ✓ bench radv: `DASH_VIDEO_START=2560x1440` and `5120x1440` → frame 2560x1440, textures/geometry finer than 720p upscaled (`DASH_NGPU_DUMP`); menu text nearly identical (? glyphs rasterised at 720p). `squelette` forced to 2x = KO against the 1x references (edge antialiasing only, diff image looked at). ✗ Deck.
- Cost, Kinect Adventures! `RT_PRESENT_MODE_SIZE` 2560x1440, internal frame 2560x1440 looked at, RADV Renoir: renderer thread ~2 → 12..23 ms/frame, GPU 1..4.5 → 1.5..16 ms, ~94 → ~44 FPS (screens not identical between runs).
- ✗ true 32:9 (wider field of view): `SetWidth` unused here; needs each program's camera/layout widened (Skate1Native: patches the game's 16/9 constants + `interface_vertex_shaders`), Dashboard XUI unmeasured.

## Shader constants (25/12)

- Per draw, only the 256-byte blocks of `c0..c255` that the bound VS/PS can read are compared, byte-swapped and uploaded (`ngpu_core/src/constant_extent.h`, from the SPIR-V at shader load: `OpIAdd base constant`). Relative addressing (`a0`/`aL`) or any unknown use → whole 4 KB bank.
- Crackdown, 118 shaders: 2.1 blocks read of 16 on average (Xbox compiler puts literals at c2xx → a prefix length saved nothing: 22.08 → 21.74 ms). Full bank: VS 9, PS 5 (8 + 2 dynamic).
- Crackdown hall, RADV desktop, renderer thread, A/B ×2: 21.2 → 18.7..19.1 ms/image, 69..71 → 62..63 % of a core, libc share under `Draw` 8.7 → 4.3 %; 32.2 images/s both (game's own pace). ✗ Deck, ✗ Trials HD / KA / Dashboard timing.
- `DASH_NGPU_FULLCONSTANTS=1` = 4 KB (A/B). `DASH_NGPU_POISONCONSTANTS=1` = `NaN` over everything not copied: a missed read shows (clean: Crackdown hall + pause, Dashboard Welcome).

## Frame cap, cadence log (25/12)

- Recompiled games only (✗ Dashboard): `ngpu::PaceSwap` (`native_gpu/src/frame_pace.h`) once per guest frame: `XdFrontOnSwap` and, PM4 path, `XdFrontPm4Swap` (stream reader waits, game follows by fences). Default = the title's own rate; unreadable → 60, none for a title linking `NUI*` static libs. `DASH_NGPU_FPS=<n>` wins, 0 = none; set by the Dashboard from the player's choice (`jeux.md` « Game options »). Log `[ngpu] limite d'images : …` (on change, ≤ 20).
- Title rate = D3DDevice `PresentationInterval`, re-read every frame (`NotePresentInterval`): 0/1 → 60, 2 → 30, 4 → 20, other (0x80000000 immediate) → unreadable. Offset: `d3d_match.py present_interval_offset` (flip emitter `lwz D; cmplwi 0; bc; cmplwi 1; bc; cmplwi 2; bc`, hit nearest `Swap`) → `kPresentIntervalOffset`; Offsets: KA 13808, Trials HD 13596, Fusion 14000, Crackdown 13220, Skate 13572. Measured: KA, Crackdown = 2; Fusion = 1. Skate port: fixed 30 (field ≤ 1, presents every vblank when quick; 30 on console). Game built before → rebuild (`changements.json` 4).
- Cadence: `[ngpu] cadence WxH : … images/s, la plus lente … ms, … > 50 ms, … > 100 ms, … pauses > 2 s ; … pipelines compiles en … ms` every `DASH_NGPU_PACING` s (30; 0 = silent), Dashboard included; gaps > 2 s counted apart.
- RADV desktop before the cap: KA 79-106 FPS, Skate 188-446, Trials 65-93; Trials worst frame 1051 ms in a window compiling 113 pipelines (991 ms). ✗ Deck.

## Kinect Dashboard 13604 (`front_profile.cpp`), D3D 2.0.20158

Family `dash-13604` (`d3d_signatures/references.toml`); `d3d_match analyze` (measured 2/12): supported, 11/11 required, 3/4 optional (✗ `GpuBeginShaderConstantF4`), 25/35 roles ≥0.85; with `--exclude dash-13604`: supported too (23/35). Circular for addresses; proof = rendering.

| role | address | detail |
|---|---|---|
| Begin/EndVertices | `927E0A58`/`927E0A48` | (dev,prim,n,stride)→ptr; const `+1920/+6016` |
| DrawVerticesUP | `927E0F18` | wraps Begin (End inlined `+13652→+48`) |
| DrawIndexedVerticesUP | `927E14A0` | (dev,prim,min,n,nIdx,idx,fmt,verts, stride `r1+84`) |
| DrawVertices/Indexed | `927E1540`/`927E1958` | index buffer `+12612` |
| ClearF | `92195E98` | (dev,flags,rect*,color4f*,f1=z,r8=stencil); ← `92195FC0`, BeginTiling |
| BeginTiling | `92196370` | (dev,flags,count,rects{x1,y1,x2,y2},color*,f1,r9) → if !(flags&1): ClearF(63) {0,0,max tile w,h}, own viewport; hooked: clear = union of tiles on the image's host surface (`ClearCall::surface_width`; before: 600-wide surface → OOBE avatars `1B7BC000/1B35C000/1AEFC000` kept previous frame at x ≥ 600 = nested copies) |
| Resolve | `921A6908` / internal `921A57B8` (+2 args) | `RB_COPY_DEST_BASE +10780`; public Swap `9218F138` |
| Swap | `9218EAB0` | VdSwap |
| CreateVS/PS | `9219D0F0`/`9219CF08` | VS: header 40 + 832 vfetch, virtual `+872`, patched physical microcode `+32`; PS: virt `+40`, phys `+24` |
| SetVS/PS | `9219C8C8`/`9219C6C0` | `dev+12872/+12868` |
| SetTexture | `92191348` | fetch `dev+(stage+48)*24` |
| Vblank | `9218E290` | ← `92196F30`, counter `+16760` |
| WaitFence/Drain/Second | `92197358`/`92196CA8`/`92196C10` | `+10896 +10908 +60 +4` |

- Canonical except `vertex_shader 12872`, `pixel_shader 12868`, `index_buffer 12612` (`Canonicalize`). Constants/fetch written directly into device → ✗ hooks Set*ConstantF/SetTexture. Clip planes `dev+10272` (6×f4) outside shadow.
- Per-title profiles (`native_gpu/profiles/{dash,avatar,biometric}13604.h` + `src/<title>13604_entries.inc`): same D3D library, addresses differ; optional hook = `#ifdef NGP_X`. `kNuiRanges` = return addresses of the NUI library (dash, avatar: `dashnui.xex`; biometric: linked in the title). `kWindowCoordsVte` = `PA_CL_VTE_CNTL` honoured outside PM4 (biometric, avatar; any VS translation mode, ORIGIN 0027). ✓ avatar 25/12: unfocused menu tiles and side preview columns invisible = dimmed tiles pre-rendered off-screen at frame 1 (52 × VS `1154E5780AC352FF` / PS `9A65B76BF6FFDDED` → resolve 160x235, VTE `0x400`); VTE ignored → pixel quad taken as NDC → resolved alpha 0. Draw in window coords under a profile with `false` → log `sommets en coordonnees de fenetre ignores`. Oracle's 1 px lines at the bottom/right of the dimmed side tiles (absent natively) = oracle artifact, ✗ fix: in its guest memory (`--readback_resolve=full`) the resolved 128x128 tiles have odd columns that differ from even ones (fill rows 13..111 vs 14..113, same with `--render_target_path_vulkan=fsi`; impossible from the guest quads, which follow a transparent full clear), rows 112/127 = EDRAM leftovers of the main render → bottom line. Right line: same olive colour, source texel ✗ found (?). ? `dash13604` still `false`: the Kinect Hub bench scenario logs 6 VS in window coords (`menus`: 0); `true` passes `menus`/`squelette`, visible effect not measured.
- VS linking (decompiled from biometric, dash same library ?): `sub_921048E8`(dev, dirty) before each draw; normal: vfetch patched in the object's physical copy; VS outputs ≠ PS inputs, or copy still used by the GPU → `sub_92104510`: microcode copied and linked in the command buffer (`IM_LOAD_IMMEDIATE` 0x2B), object keeps empty vfetch (fmt 0, stride 0). Hooks `NGP_LinkShaders`/`NGP_LoadShaderInline` (biometric only) → `CopyLoadedVs`. Symptom: skinned mesh missing (heads); diag `DASH_NGPU_VFLOG`.
- Hooks: null GPU+vblank, BeginVertices (closed at next tracked D3D call), DrawIndexedVerticesUP, Draw(Indexed)Vertices, ClearF, Resolve, Swap. VS microcode read after original; 4th vertex of rect lists deduced from vfetch; shader objects read from memory at 1st draw.
- Clip: `PA_CL_CLIP_CNTL`(2204) bits0-5 (`0008000F`), 2 opposite planes = zero-width slit; axial planes → scissor; empty = draw skipped; oblique planes (24/12) → `DrawCall::clip_mask`/`clip_planes` → spec constant bits 8..13 + `SharedConstants` + 3232 (6 float4) → `xeClipDistances` (`shader_common.h`, ORIGIN 0026), `SV_ClipDistance0/1` on every VS, clip space = exported position before `g_ScreenMul` and half-pixel; needs `shaderClipDistance` (plume enables all device features). Stat « draws with oblique user clip planes »; `DASH_NGPU_DIAG=1` → `[ngpu] plan oblique` (12 first draws). Measured: Kinect Hub opening (`--etat base --capteur rec6`), vs 409A4BB0 ps 409A5750, mask 0F (p0/p2 axial, p1/p3 tilted), 129 draws in 1800 images; first 12 (`out.log`): 11 entirely offscreen (x/w > 1), 1 on the right edge (x/w 0.88..1.35). Forced plane (1,1,0,0) on every draw keeps the upper-right half ✓ (orientation); rendering of an on-screen guest oblique edge ✗ looked at. PM4 front: planes ✗ read.
- Draw without PS (`ps_key 0`) = depth/stencil pass (pipeline without fragment); My Xbox avatar 6/frame (vs `410C3FD0/410C44E0`, color mask 0, LEQUAL). Without PS with color write: ignored, reported 1×.
- dashnui: `InsertCallback` relayed (`null_gpu.cpp`, thread `native-gpu-callbacks`) → `kinect_hle.md`.

## XAM HUD (`NGPU_HUD`, 2nd core)

Detail → `xam_recompile.md`. Layout `hud_xam13604.h`: canonical registers+1088; current shaders `+12944` PS, `+12948` VS. Objects: old container `102A0E0x` (VS `+592`, PS `+52`), microcode `+28/+0C`; XXH3 key vfetch=0; `hud_shaders.py` → `<clé>.spv/.cont`. `window_coords_vte`: HUD reads `PA_CL_VTE_CNTL` (bits 0-3 = 0 → window coords via `g_ScreenMul`/`g_ScreenAdd`: Kinect Tuner depth image). Output `ReadResolved` (WaitIdle+new buffer, OK ~30 fps) → `ngpu::HudComposite` (bilinear).

## 6770 facade (deferred)

Addresses, tables, display ramp: `git show a3b684cf:docs/historique/ngpu_core.md`.

## Shaders

- BE container: `flags` (`102A1100` PS, `102A1101` VS), virtualSize, physicalSize, constantTableOffset (CTAB), definitionTableOffset, shaderOffset; microcode `c+virtualSize+physicalOffset`; ✗ loop/call. Never versioned.
- Tools: `build_xenosrecomp.sh` (builds `xenosrecomp/`+dxc; `CC=clang CXX=clang++`, Release = `-DNDEBUG`, asserts off: malformed container → message + exit 2, unwritable output → exit 1), `xenos_batch.py` (1 proc/shader → `dxc-linux -spirv`), `dash_shaders.py extract|translate|keys|missing`, `hud_shaders.py`, `re/analyse_d3d.py shaders|familles|cf|api|who|extract`.
- Changes vs upstream (numbers = `xenosrecomp/ORIGIN.md`): 0001 microcode key (no zstd); 0002 no constant table + unnamed cN/sN; 0003-4 memexport (under `XENOS_RECOMP_NGPU`; Trials part removed 10/12); 0005 tfetch masked 16; 0006 VS samplelevel + dedup; 0007 texcoord8; 0008 13604 VS headers; 0009 indexed vfetch; 0010 PS loops; 0011 dashnui 64 registers, unnamed export skipped; 0012 generic: skipped shader non-fatal, VS kill/interpolators; 0013 3D fetch offset; 0014 16-bit memexport element; 0015 relative constants w/o table (`xr_crel`, skinning); 0016 location 22 = Position 4; 0017 `setTexLOD`; 0018 co-issue, `cexec`, loop break, relative arrays, malformed containers (46/466 Dashboard SPIR-V); 0019 Denorm texel offset; 0020 VS samplers; 0021 integer byte normals; 0022 computed vertex index; 0023 gamma texture sign; 0024 TESSFACTOR0 = location 23; 0026 user clip distances.
- Translator variables: `XENOS_RECOMP_NO_ZSTD=1` (uncompressed SPIR-V cache), `XENOS_RECOMP_OLD_MINI` (A/B of the mini vertex fetch).
- 13604: 258 containers. ✗ VS with tfetch (sampler 19; XenosRecomp 0-15, core 16 fetch) e.g. `2F1495350021EBE2` (created at runtime). Failures: `<root>/shaders/<partie>-echecs.txt`.
- 6770: 221 (UI 70 ✓; WMV 151: 64 VS memexport ✗). 
- Lookup: `DASH_NGPU_SHADERS` / `DASH_HUD_SHADERS` else `<game_data_root>/shaders/{dash,hud}` (`dash_app_base.cpp`); title swap to avatar editor → `DASH_NGPU_SHADERS` = `…/shaders/avatar` (`dash_title_swap.cpp` `SetShaderDir`). Folder missing: 1 line `[ngpu] ERREUR`; incomplete: 1/shader. `DASH_NGPU_MISSING=d` writes missing containers (`DASH_NGPU_MISSING_ALL=1`: every one seen) → `dash_shaders.py missing`.
- AppImage import (`xenondash_import.py --native-shaders`): dash ← `dash.xex`, hud ← `$flash_xam.xex` (→`<root>/xam.xex`, rekey: `cryptography` if present, else `libcrypto`, else pure Python), avatar ← `SystemExtPartition/20352400/AvatarEditor.xex`, biometric ← `…/BiometricSetup.xex` (absent = skipped; `ngpu_from=dashnui.xex`: NUI shaders linked in the title, 41/41 same keys, translated NGPU); containers at any address (biometric: odd ones); failed part `ÉCHEC` without aborting. `dashnui.xex` containers (41) and `Guide.NuiTroubleshooter.xex` ones (9, Tuner) translated with `XENOS_RECOMP_NGPU=1` (without: 0 skeleton / Tuner image off-screen), + `DASH_NGPU_KEYS` (dash VS `CE950F3EB8C7788D` memexport, biometric VS `18D3D6C39B47C97A`); others without. `g_ScreenMul`/`g_ScreenAdd` = every mode (ORIGIN 0027). `<partie>.stamp` = XEX SHA + XenosRecomp binary + `SHADER_VERSION` (12, bump it when only `shader_common.h` or the host ↔ shader convention changes); `--regen-shaders`. Translated in parallel (`dash_shaders.py` `batch`: cores - 1, ≤ 8, `XENOS_RECOMP_THREADS`; 259 dash shaders 9.1 → 1.6 s here, Deck ✗ measured); resumed after a kill: `shaders/.new-<part>.travail-out/memo.jsonl` (`-ngpu-out` in NGPU mode; dash, avatar; hud = temp dir, not resumed) = container + translator + header + mode → result, failures included. `usr/share/xenondash/gpu`=`native`. Tools: `XD_XENOSRECOMP`, `XD_XXHSUM`.

## Parity (lavapipe, `framecmp.py` vs oracle)

Oracle doubles presses: pair by content. Noise oracle/oracle 0.01 (13604), 1.84 (6770). Mean diff /255, PSNR, px>32: Welcome 2.44/33.5/0.49 %; My Xbox 1.76/36.1/0.23 %; Game Library 2.25/35.8/0.16 %; Xbox LIVE 2.55. 6770 Games 3.40/32.8 (old backend 14.3). Target <6 ✓. ~25 fps (~54 draws) vs oracle ~12. Gaps: approximated gamma ramp, ✗ MSAA (oracle 2x), gradient filtering. Measured before `-xam` variant, not redone.

## Limits / remaining

- 2 Vulkan devices (plume + `vk_backend` SDL), CPU copy (`VkPresentPacked`); same `ReadResolved` → plume swapchain on SDL window.
- ⚠ volk masks loader symbols (crash `vkEnumerateInstanceExtensionProperties`) → force-included renaming header; link `libX11`, Vulkan 1.4 headers.
- VTF: VS read fetch 16-19 (PM4 and D3D, 4/12); D3D memexport ✓ (windows `COHER_DEST_BASE_n`, 4 MiB, 8 max, recycled; range = stream constants x = `0x40000000|addr>>2`, y/z/w tag `4B000000`). `_generic` D3D draws (`late_exports`, Trials HD GPU particles: exhaust + fire, VS `91B6D6FE62A06D60`): consecutive draws with the same streams = 1 batch, no GPU wait; words changed by the GPU copied back 1 frame late (`CopyLateExports`). Each batch is submitted at once with its own fence (`SubmitExports`); copy-back waits for that fence only (`WaitPreviousExports`), ✗ the frame fence: the GPU started the frame once its recording ended, so the next frame waited 16 ms. Measured Ring of Fire (RADV desktop): wait per draw 10 FPS. Start scene, quiet machine (load ~2): 60 (cap) with export fence, frame fence or `DASH_NGPU_PM4EXPORT=0` (no flames), GPU busy 45 vs 42 %. Same, CPU contended (load 11-20): frame fence 29.5 (copy-back wait 16 ms), `DASH_NGPU_SPLIT=100` alone 43-45, export fence 51 (wait 0.1), export off 60; rest = particle work (copy ~0.9 ms CPU, 2 MiB/frame, draws). PM4 draws: copy-back after draw. PM4 (`Pm4Reg`): each `CP_COHER_BASE` after exporting draw copied back (several streams → several ranges, internal draws between), range extended to end of eA stream of same base (VS/PS). ✗ oblique clip on PM4, WMV (memexport → software decoding), MSAA (4x = sample grid, `games/_generic` only), 565 textures, 2_10_10_10 vertex outside normals/tangents, `SetStreamSource+SetIndices` 6770, offscreen targets unexercised, 17559, Dashboard `LoadPipelineCache`, comparison outside hub.
- ✗ `.sk1c` replay (`ngpu_core/tools/replay`) never run.
- Computed vertex index (`vertex_index.h`, same decision in XenosRecomp and renderer): element read from memory by `xeIndexedVertexFetch` (table at `SharedConstants` + 288: address, stride, format, offset, size, sign/integer/exponent/swizzle of the patched vfetch). Static streams = cached guest buffer; rewritten ≥ 3 times = copy per draw.
- Texture sign 3 = gamma (`TextureFetch::signs`, `GammaComponents` → bits 28-31 of the descriptor index → `xeGammaToLinear`): piecewise-linear curve, not sRGB (dark tones 2x brighter). Ignored before 23/12: colour textures of linear-light games too bright (KA light shafts blown out). Copies of an 8_8_8_8_GAMMA target keep linear values (`linear_stored`), not converted again. ✗ signs mixed or 2 (biased): stat « texture signs N ». A/B: `DASH_NGPU_NOTEXGAMMA=1`. Trials Fusion 23/12 (Training 1, same route, build of 21/12 vs new, captures looked at): same image, no regression. `?` Skate, Crackdown not re-judged.
- `Profile::split_draws` (Kinect games: 100, `DASH_NGPU_SPLIT`): scene sent to the GPU in slices → player tracking (other device) waits for a slice, not for the frame: KA 13.5 → 18 skeletons/s, same FPS. Low global priority of the scene queue: ✗ no gain, removed.
- Vertex words converted once per stream offset (`convertOnce`): several elements on the same bytes (UE3 points missing UV sets at the last one) swapped halves twice → U/V transposed. Two different conversions on one word: stat « vertex word read by two elements in different ways ».
- Depth copies (D3D): R32_FLOAT twin of the packed image (key `address|0x80000000`) from the 1st 22/23 fetch on (`depth_fetched_`). Packed depth 1.0 was 0 (2^24 rounding).
- `TrackEdram` + `Profile::edram_color_bits` (generic games): a colour target over the tiles of another 32-bit format (same base, pitch, MSAA) receives its bits (7e3 ↔ 8_8_8_8, `resolve.hlsl` modes 7/8) instead of a clear. Target 2_10_10_10 fixed shares the 7e3 image, values linear: raw copies stay consistent.
- `TrackEdram`: 800x320 passes (base 0x5A0, `RB_DEPTHCONTROL …734`) erased 200 tiles of main surface (1280x720 MSAA 2x, tile 80x8, 16 columns) (Tuner).
- Unknown front → neutral front (stale front = black screen). Readback: `COPY_SOURCE` + `vkCmdCopyImageToBuffer` + fence; 0.63 ms mean, 34.8 ms first; scale ≠ 1 refused.
- PS shadow per XDK: 5632/6132 = 12684, 20158 = 12868, 17559/21256 = 13068; fence 17559/21256 = 11024/11036.

- PM4 resolve/targets (Trials Fusion, 16/12, details + diag env → `jeux_fusion.md`): host surface key = format class (`format_class`: 2_10_10_10_FLOAT and `_AS_16_16_16_16` share one image per EDRAM base); depth resolve also writes R32_FLOAT copy (key `address|0x80000000`) for `k_24_8`/`k_24_8_FLOAT` fetch; resolve with `RB_COPY_DEST_INFO` R/B swap (bit 24 of reg `0x231B`) direct for 8_8_8_8; 16_FLOAT / 16_16_FLOAT dest 30/31 kept float; descriptor slots of re-resolved textures retired at end of frame (`retired_slots_`); stacked 32×32×N 8_8_8_8 texture cut from a resolved strip (`ResolvedStrip`, off: `DASH_NGPU_GPURES=0`).

## Build / test / diag

```
tools/build_xenosrecomp.sh
python3 -I tools/dash_shaders.py extract <dash.pe> work/bins13604 && python3 -I tools/dash_shaders.py translate work/bins13604 work/shaders13604_keys
DASH_NGPU_SHADERS=work/shaders13604_keys dashboards/2.0.13604.0/out/build/linux-amd64-relwithdebinfo/dash --game_data_root=<assets>
python3 -I tools/d3d_match.py analyze dashboards/2.0.13604.0/assets/dash.xex | head    # supported: true
cmake -S ngpu_core -B <tmp> -G Ninja && ninja -C <tmp>                                     # core only, CXX=clang++
python3 tools/framecmp.py --noise o1.png o2.png natif.png
dashboards/2.0.13604.0/e2e_natif.sh [s] [display]
native_gpu/tools/run_headless_native.sh <display> <s> <nom>                                # DASH_BIN=oracle
```
- Oracle: loader opens `librtgpu-xenos.so` next to `dash` (`gpu_plugin_loader.cpp`; name checked by `test_greffon_xenos.py`), not put there by `xd build` → `ln -s <repo>/out/runtime/stage/lib/librtgpu-xenos.so <build>/` (⚠ link, not copy: plugin ≠ runtime build → crash at boot).
- Diag: `DASH_NGPU_{DRAWINFO=img|<f> (touch f = next frame; draws, clears, resolves), RESOLVEDUMP_FRAME=img (every resolve of frame img, like `RESOLVEDUMP_FILE`), DRAWRANGE=a:b, DRAWSKIP=a:b, REGVARY=img, REGDUMP=img, DUMP=img:f.ppm, DUMPRES, STATS=1, EVLOG, GAMMA, PIXLOG, TEXPIX, POINT=1, NODRAW=1, UPMAX=N, NUIDUMP, NUIREADBACK=0, GPUCALLBACKS=0}`. `DASH_NGPU_PIXLOG=img:x,y`. `DASH_NGPU_HIDE_FILE=<f>`: low 32 bits (hex) of VS/PS keys not drawn, re-read every frame → live bisection (an object drawn in several passes: hide them all, else its depth leaves a black shape). `DASH_NGPU_RESOLVELOG=1`, `_CLEARLOG=1`: every copy/clear. PM4 GPU-resident reads (`docs/kinect_skeleton.md` « NUI cadence »): `DASH_NGPU_GPURES=0`, `DASH_NGPU_GPURES_OFF` (list: pile k8 k1616 masque direct), `DASH_NGPU_GPURES_LOG=1`, `DASH_NGPU_FLUSHWHY=1`. `DASH_NGPU_OBSERVE=N`+xenos (oracle draws first N) vs `UPMAX` → 1st divergent draw. `DASH_NGPU_DIAG=1` → `[ngpu-diag]` (fps, time/600 frames, HUD loop, present breakdown: conversion, acquire, submit, queuepresent, barrier, waitidle). `DASH_NGPU_PRESENT_NOIDLE=1`: present without `vkQueueWaitIdle` (trial). `DASH_NGPU_NUIDEFER=0`: dashnui copy readbacks synchronous (old path). `DASH_NGPU_NUIFMT=1`: dashnui copy format pairs (`[nui-fmt]`). `DASH_NGPU_PM4HASH=1`: PM4 front textures compared by hash at each draw (old path). Old paths (dashnui): `DASH_NGPU_PM4INPLACE=0` (new image per rewrite), `DASH_NGPU_ALIASGPU=0` (color → depth alias by CPU; else `shaders/alias_depth.comp`, regenerated by `tools/compile_alias_shader.sh`), `DASH_NGPU_WBFAST=0` (copy conversion pixel by pixel), `DASH_NGPU_FLUSHEXACT=0` (16 B/pixel bounds). Checks: `DASH_NGPU_WBCHECK=1` (fast vs general paths, `[wbcheck]`), `DASH_NGPU_FLUSHWHY=1` (`[flushwhy]`), `DASH_NGPU_PM4KEEP=1` (+`_LOG`, trial ✗).
- Diag valid in a generic game (`xd jeu <jeu> lance --env …`): `DRAWTEX=99999` + `xd jeu <jeu> image` (passes, draws by state; adds textures and constants to the log), `DRAWTEX_VERTS=1`, `DUMPPC`/`DUMPVC` (constants), `TEXTRACE=<address>`, `TEXSTAT`, `TEXLOG`, `TEXDUMP`, `MEMLOG=1`, `DIAG=1`, `HIDE_FILE`, `VFLOG=1` (vertex formats), `SHADEROVR=<16-digit key>:<f.spv>`. Facades of the Dashboard only: `DRAWINFO`, `REGDUMP`, `PIXLOG`, `EVLOG`.
- Probe shader (a value seen on screen): `xd jeu <jeu> shader <key>` writes the HLSL → edit → `xenosrecomp/thirdparty/dxc-bin` `dxc-linux -T ps_6_0 -HV 2021 -all-resources-bound -spirv -fvk-use-dx-layout -E main` → `DASH_NGPU_SHADEROVR`. HLSL 2021: `select()`, ✗ vector ternary.

Old docs: `git show 9aed018:docs/{ngpu_core,rendu_natif}.md`.

- XenosRecomp fetch opcodes: 17 (getCompTexLOD) handled by `getLod2D` (`shader_recompiler.cpp` `computedLod`, 19/12); 24 (`setTexLOD`) → `texLod` (0017); both only under `XENOS_RECOMP_NGPU`; 18, 25, 26 still silently ignored.

- Resolve of an 8_8_8_8 target (`resolve.hlsl`): mode 3 (x = blue) = D3D A8R8G8B8 copy (`RB_COPY_DEST_INFO` bit 24 = 1); dest k_8_8_8_8 WITHOUT swap = mode 0 (x = red, 20/12). Before: R/B exchanged in guest memory for the Trials Fusion VT request image (256x128, `0x231B` = `302`, CPU reads (R,G,B,A) = (Xlocal, Ylocal, cellY*16+cellX, L)) → B = 12 instead of 16 → page never requested, terrain albedo ✗. After: request image (12,233,16,10), `vtex_terrain0_*` read (94 reads/race vs 0), objects pages read; image still pastel (next cause open). `DASH_NGPU_RESOLVE_SWAP8888=1` = old behaviour. Menus suite OK 20/12.
- PM4 copy REGION (20/12): resolve rect = `PA_SC_WINDOW_SCISSOR_TL/BR` (regs 0x2081/0x2082, origin 0) when smaller than `RB_COPY_DEST_PITCH` pitch x height by >= 1 tile (`XdFrontPm4Copy` → `ResolveCall::has_rect`; color, dest format ≠ 61); `Renderer::Resolve` `partialW/H` → host image = the region only (was pitch x height, rest = noise; page-table copies of Trials Fusion = 8x8..256x256 in a 2048² k_1_5_5_5). `XD_PM4_NOREGION=1` / `DASH_NGPU_NOPARTIALRESOLVE=1` = old. Region origin ≠ (0,0) or dest point → old path. Other PM4 titles/Dashboard: menus suite OK.
- k_1_5_5_5 with `is_integer` (num_format 1): `TextureScaling` → `R16G16B16A16_FLOAT` = raw fields R5,G5,B5 (0..31), A (0/1) × 2^exp_adjust (`xenos::Expand1555Integer`, exact in half); non-integer = `Expand1555` RGBA8 as before. `DASH_NGPU_NO1555INT=1` = old. Diag: `DASH_NGPU_TEXSTAT=<addr hex>` (+ table histogram for such a texture, level 0), `DASH_NGPU_TEXTRACE=<addr hex>` (path taken per lookup: inserted/dirty/stamp, 400 lines), `XD_PM4_TABLELOG=1` (k_1_5_5_5 write-backs). Write-back of k_1_5_5_5 copies to guest memory = default ON since 21/12 (`XD_PM4_PAGETABLE=0` = off; feeds the Trials Fusion VT page table, whole texture re-uploaded each frame).
- VT request diag (frame dumped, `DASH_NGPU_DRAWTEX=N` + `RESOLVEDUMP_FILE`): `DASH_NGPU_{REQLOG=1 (c16/c17, count per draw of surface `04000140`), REQSKIP_FILE=f (hex list of VS lo32 skipped in the request pass, re-read per draw), REQCOUNT_FILE=f ("min max [only]": F6708141 draws outside [min,max] skipped, only=1 → every other draw too), SHADEROVR=<key 16 hex>:<f.spv> (replaces a shader's SPIR-V: probe PS output, `spirv-dis`/`spirv-as --target-env vulkan1.1`), UVLOG=1 (uv column of VS F6708141)}`. ⚠ PPM dump = guest-memory order, not shader order, when mode 3 is used (R/B swapped): probe with a constant colour first.
- Rect list (prim 8, PM4 draws): 4th vertex = `v_a + v_b - v_pivot`, pivot = right-angle corner; Fusion pivot = v1 (shader assumes v0) → vertices rotated per draw (`DASH_NGPU_NORECTPIVOT=1` = off). Stencil: front/back faces swapped when two-sided and `PA_SU_SC_MODE_CNTL` bit 2 = 0 (`DASH_NGPU_NOSTENCILFACESWAP=1` = off). Diag: `DASH_NGPU_{STENCILDUMP=dir, STENCILTRACE, STENCILOVR=file, RECTLOG, SKIPVS=hex,…}`.
