# Trials Fusion / Fusion PM4 (split from `jeux_generique.md`)

Read by section (`tools/xd lis d.md:title`). Generic recompiler, d3d_match, families → `jeux_generique.md`. Investigation narrative: `git show a3b684cf:docs/jeux_fusion.md`.

## PM4 path: GPU HLE (native, ✗ plugin xenos, ✗ GPU emulation)

- Automatic (28/12, user decision): `supported` false (matcher) → PM4, ✗ refusal; `recipe_build` writes `xd_mode.generated.h` (`kXdPm4Default`) and generates only `STREAM_ROLES` hooks (`recipe_profiles.py`: shader creation, `Swap` cadence, NUI/video logs; ✗ draw/wait hooks). `XD_PM4=1` forces (D3D hooks then inert), `0` = D3D hooks.
- Boundary = the console's hardware, like kernel/XAM HLE: `Vd*` exports (`xboxkrnl_video.cpp`: ring `VdInitializeRingBuffer`/`VdEnableRingBufferRPtrWriteBack`, interrupt callback) + MMIO `0x7FC80000` (register `0x1C5` = CP_RB_WPTR). `runtime/src/graphics/guest_gpu.cpp` (`GuestGpu`, in `rtcore`): MMIO, vblank thread, interrupts, `CommandProcessor` (ring, type0-3, registers, scratch write-back, COHER, WAIT_REG_MEM, EVENT_WRITE_SHD fences, MEM_WRITE, INTERRUPT, XE_SWAP). Plugin `rtgpu-xenos` = `GraphicsSystem : GuestGpu` + presentation (oracle only).
- PM4 packets (28/12): register waits, constant loads, per-tile draws, immediate indices (index-memory byte swap honoured); formats from KGSL / Mesa a2xx, guesses marked `?` in code. ✗ `COND_EXEC`, `SET_STATE`, `DRAW_INDX_2_BIN` (no source: words skipped, warning).
- PM4 occlusion (`EVENT_WRITE_ZPD`, `query_front.cpp`, 28/12): 32-byte record at `RB_SAMPLE_COUNT_ADDR`, end at the counters, begin +32 (layout from D3D, `?` on a PM4 game); counted by Vulkan per band, « visible » if a draw of the query was skipped; `XD_OCCLUSION=0` = fixed count. ✗ seen in a game (none reached emits it; log `premier EVENT_WRITE_ZPD`).
- `games/_generic/native/pm4_gpu.cpp`: `NativeCommandProcessor` (`LoadShader` = microcode key only, `IssueDraw`, copy = `RB_MODECONTROL(0x2208)&7 == 6`, `IssueSwap`) → `XdFrontPm4Draw`/`Copy`/`Swap`; installed by `generic_app.h` (`RuntimeConfig::graphics = CreateNativeGuestGpu()`). Null GPU (`null_gpu.cpp`) inactive in PM4: no fake vblank/fence.
- Fences held (30/12): the render thread reads vertices, indices, textures from guest memory after the packet is parsed → a fence reaches the game only once the draws before it have read theirs. `EVENT_WRITE_SHD` → `CommandProcessor::WriteFence` → `XdFrontPm4Fence`: frame so far handed over as a part (`Pm4HandOver`), value stored by the render thread, parser not stopped; `INTERRUPT`, `MEM_WRITE`, `REG_TO_MEM`, `COND_WRITE`, scratch write-back → `OnGuestSignal` → `XdFrontPm4Signal`: parser waits (it may read these words back). Without a fence, parts of ≥ 24 calls whenever the render thread is free. After a fence: `Renderer::GuestMemoryReused` (texture and upload caches). `XD_PM4_FENCE=0` = value stored at parse (old); `DASH_NGPU_DIAG=1` → `barrieres`, `morceaux` per frame. ⚠ An open frame spans several parts: NUI jobs and query answers must not close it (`g_frame_open`). `VdSwap`/interrupt delivery = runtime's.
- Shaders: synthetic containers (`BuildContainer`) for inline and by-address IM_LOAD; vfetch absent from header → `xeRawVertexFetch`. Untranslated dumps → `missing_shaders/` → rebuild. `OnShaderCreate` (`front.cpp`) ignores an object whose control flow leaves `shader->size` (`ngpu::MicrocodeEnd`: microcode not written yet); XenosRecomp discards such a shader (`microcode tronque`, `tools/tests/test_xenosrecomp_microcode.py`).
- State: `Pm4Snapshot` (`front.cpp`). `recipe_rev` covers `native_gpu/src`; generic project copies `games/_generic/native/` whole (AppImage ✗ tried on Deck).
- Formats added: `DXT5A` → R8, `k_1_5_5_5` → RGBA8 (integer fetch → R16G16B16A16_FLOAT raw fields, `Expand1555Integer`), linear 3D textures (`UntileTexture3D`), 2_10_10_10 normals/tangents, `setTexLOD` + `lodBias` (xenosrecomp 0017), fetch 17 `getCompTexLOD`.

## Fusion freeze = guest fiber switch (✓ fixed)

`sub_82B48D10` (switch, ends in `__imp__KeSetCurrentStackPointers`; entry thunk `82B48D00`): recompiled, the jump is call + return → caller's host stack with the target's guest registers → queue loop `sub_82265DC0` spins. Fix, generic: `KeSetCurrentStackPointers_entry` (`xboxkrnl_threading.cpp`), host ucontext per guest fiber, key = guest r1; opt-in `EnableHostFiberSwitch(true)` from `XdFrontStart`. ⚠ XAM's own patch (`xam_fiber_switch.cpp`) must `SuppressHostFiberSwitch`, else double switch → XAM bugcheck at boot in title mode.

## Trials race: causes fixed (16-21/12, RADV)

`renderer.cpp` = `ngpu_core/src/renderer.cpp`, `front.cpp` = `games/_generic/native/front.cpp`.

| symptom | cause → fix |
|---|---|
| sky on an empty image | host surface key held raw guest format → `format_class` |
| lights/composite skip depth | `k_24_8` fetch → R32_FLOAT copy of each depth resolve (`address\|0x80000000`); at render scale ≥ 2 copy made at guest size (`DASH_NGPU_NO_SCALED_DEPTHCOPY=1`) |
| bloom/LUT/luminance black | swapped 8_8_8_8 and 16_FLOAT resolves not served directly; stacked LUT cut from a strip (`ResolvedStrip`) |
| screen black unless dumping | retired texture kept its descriptor slot → `retired_slots_` |
| 31-44 FPS → 60 | present thread (`SubmitPresent`, `XD_PRESENT_THREAD=0`); vertex fetch constants cached per image |
| 94 % of depth never cleared | 4x MSAA = grid of samples: image keyed by sample width (`Renderer::MsaaGrid`, `msaa_grid`, `DASH_NGPU_NOMSAAGRID=1`) |
| props and bike absent | guest CPU occlusion (`sub_82818D60`) reads Hi-Z levels never written back → `Rb16Mode` 5 (`XD_PM4_RB16=0` = old) |
| half screen missing (diagonal) | rect list right-angle pivot at v1 → rotate vertices (`DASH_NGPU_NORECTPIVOT=1`) |
| lights never lit | stencil front/back not swapped (`DASH_NGPU_NOSTENCILFACESWAP=1`) |
| terrain VT pages never requested | CPU never got the page-request image (colour resolves ≤ 65536 texels written back: `QueueResolveReadback`, `XD_PM4_READBACK_MAX`), and k_8_8_8_8 resolve with swap bit 0 exchanged R/B (`DASH_NGPU_RESOLVE_SWAP8888=1`) |
| terrain flat olive / patchwork | page table = read-modify-write loop over guest memory: copy region = window scissor (`XD_PM4_NOREGION=1`), 1_5_5_5 integer (`DASH_NGPU_NO1555INT=1`), `setTexLOD`, write-back keeps field values (`XD_PM4_TABLE_NOINT=1`), default on (`XD_PM4_PAGETABLE=0`) |
| bike, rails, crates, Track Editor trees/buildings in one flat colour (30/12) | their VT pages loaded, but table entries (levels 4-7) empty: CPU loader writes entries while the GPU copies the table over itself; our copy reaches memory 1 frame late and put the old zeros back → entry written back only if the GPU changed the texel, never over a CPU write (`ngpu::LateStores`, `gpu_stream.h`; 4 KB pages written before the copy = skipped, the game copies again next frame). Training 1 start: requested pages of z 4-7 resident 0 → all (224 of 224 while driving). `XD_PM4_TABLE_MERGE=0` = old |
| textures scrambled | D3D rewrites the vfetch swizzle at link time → `kComponentPermutation` (`DASH_NGPU_NOVTXSWZ=1`) |
| pastel veil (bloom saturated) | EXPAND fetch 27..29 = float 30..32 (`DASH_NGPU_NOEXPANDFLOAT=1`) + guest-size colour copy (`DASH_NGPU_NO_SCALED_COLORCOPY=1`) |
| export draws (loading screen) | memexport ranges copied back to guest memory (`DASH_NGPU_PM4EXPORT=0`) |
| race: flat black surfaces (format 7 decodable), before that blue haze + no emissive glow (format 7 skipped) | G-buffer resolve k_2_10_10_10 (`14F9D000`, 1024x608, never written back) read by the light pass (ps `3743B184CA54EBEC`, signs x/y biased, `exp_adjust` 1, w = material id) → GPU conversion of the resolved image (resolve mode 11, RGBA32F, w truncated: 2*`3EAAAAAA` == `3F2AAAAA` = emissive; `DASH_NGPU_GPURES_OFF=k2101010`) |
| race: B/W « cow » patches, wrong pages on floor/ramps/crates (28/12) | fence written when the PM4 is parsed, draws rendered at swap: game reuses its upload ring (`1E20E000`-`1E325000`, 1 page = 16_16_16_16 32x32; up to 5 uses of 1 address per swap) → page upload draws (VS `0B97B324A220D326` / PS `BCFF66D9EE89B905`, memexport) copied another page into the VT caches: input changed in 503 of 586 draws → fences held (30/12, « PM4 path »; the copy at parse of 28/12 removed) + textures of export draws never left for a later frame (`DrawCall::exact_textures`: the page is copied once, for good) |
| Track Editor: black world, shredded triangles, holes in the HUD, flickering (30/12) | game rewrote its vertices before the render thread read them (fence given at parse) → fences held (« PM4 path »). 5 places x 8 captures: ≥ 17 bad before, 0 after; Training 1 while driving: 8-9 of 12 captures black before, 0 after; same views, ms per frame: 34.9 → 39.7 (2460 draws, 350 of them skipped before), 31.0 → 33.6 (1385), ~40 → 36.4 (2997); parser stopped at each fence: 40.8 / 33.6 / 38.0 |
| composite exposure as if the scene were black (avgLum 0, 30/12) | luminance chain resolved on a 32-texel pitch, then read at its useful width → texture not recognised as the resolved image, stale guest memory read: top-left corner now cut on the GPU (`Renderer::ResolvedCrop`, criterion `xenos::IsCornerOfResolved`, `DASH_NGPU_NORESOLVECROP=1` = old) + adapted luminance k_16_FLOAT read by the CPU → written back (`QueueResolveReadback`). Composite `c8.x` = lerp(0.1, adapted, 0.5): Training 1 0.05 → 0.0686 |
| Trials Evolution race: white/yellow blobs, black areas (30/12) | G-buffer normals = RT1 at EDRAM `0x4EC`, cleared by the resolve (`RB_COPY_CONTROL` `00100101`); same tiles then hold the 576x336 4x particle buffer (blend `E10BE10B`, needs zero, never cleared itself); PM4 keeps foreign tiles (`keep_edram_color`) → a zero clear is now recorded per tile and zeroes the next surface taking it (`Renderer::MarkEdramCleared`, `DASH_NGPU_NOCLEARALIAS=1` = old) |
| Trials Evolution D License test 1: fire smoke black, sky/fog dark (31/12) | particle buffer and scene drawn as 8_8_8_8_GAMMA (`RB_COLOR_INFO` `000104EC`/`00010276`), resolved as 8_8_8_8, read without gamma sign (composite ps `61771057EB7616EC`: smoke rgb * rgb): console reads gamma bytes, host read linear → curve applied on read (`ngpu_core.md`, texture sign 3); fog box (24,36,33) → (63,84,79), xenos (55,74,82) |
| Trials Evolution race: 16 images/s (30/12) | export streams `1C162000`/`1D162000` = 16 MiB (decompressed vertices), 4-16 KiB written per draw, 12.5 export draws per image: each copied 16 MiB to the window, waited for the GPU (13 ms/image), compared 16 MiB → shader marks written 4 KiB pages, window refreshed only where the guest wrote (write watcher), one wait per run of draws to the same streams (`front.cpp` `RenderDeferredCalls`; `DASH_NGPU_EXPORT_FULL=1` = old) → 27 images/s, slowest 233 → 68 ms. Guest `Render` at 100 % = D3D fence wait (`82593818`), not the cause |

Facts: ps `414F4E49` = composite, `c1.w`/`c12.w` = game time (✗ exposure). Frame: shadow maps k_16_16, G-buffer MRT, lights, luminance, bloom 256x152, LUT 512x32, composite, final, HUD. VT: threads `VTLoader`/`VT*` (job pool `82BC26E8`), tables `1EABB000`, caches `1BF19000`/`1CF19000`, files `data\vtex\*_low.raw`.

## Trials Evolution (`58410AAD`): Deck 26-27/12, launch returns to Dashboard

- ✓ 1st cause (D3D-hook path, every draw `draw without a bound shader`): experimental gate keyed on the exact XDK build (21256) → older XDK + same layout = `supported`. Fixed: gate by XDK OR layout → PM4 (Fusion image relabelled 20353: D3D → PM4).
- Then `*** STOP: 0x00000000` (`KeBugCheck(0)`, `lr=829B7AB4`), `sub_82868EB0` → `sub_821FC838` → `sub_821EA650`, after 1st frames: Deck 26/12 (`2a6253cf`), 27/12 (`f47790b9`).
- ✓ cause: `sub_821EA650` = game dlmalloc `free`, `sub_829B8288` = CRT `abort()` (10 check sites). ActionScript interpreter `sub_8223A508` (Scaleform, `.pdata` `8223A508`-`822408E0`, C++ EH) split by false function entries = its IP→state table (`.rdata` `820C4598`-`820C50C0`, `xam_recompile.md`) → branches between pieces emitted as calls → returns without epilogue → caller `r31` = interpreter frame (`r1` - `0x1A30`) → `free()` of a bytecode pointer. Codegen fix `9568036e` (`without_eh_state_maps`, 27/12 14:32, after both Deck builds).
- ✓ bench: `f47790b9` → STOP 150 ms after 1st frame (4/4); same + only the `codegen_loop.py` of `9568036e` → 5400 swaps, no STOP (black screen, old renderer); current → title, main menu. Rejected: language, signed-in profile, late USB mount, real 6 ch audio, formerly stubbed kernel exports (`a14ab66f`).
- ✗ Deck retest with a current AppImage.

## Open

- Outdoors: Track Editor world correct (30/12, exposure fix above). Dirt Derby itself (white composite 21/12) not rechecked: track locked in a new career.
- FPS: median 16-18 swaps/s, Training 1, GPU-bound: deferred light quads (VS `7CE52FE8` / ps `CA54EBEC`) = 68 % of 48 ms (`DASH_NGPU_GPUPROF=1`), shaded per sample of the 4x grid (Xenos: per pixel). User's choice: 2x2 shading rate on these quads (`VK_KHR_fragment_shading_rate`: absent from Renoir RADV and lavapipe, `?` Deck RDNA2 → ✗ checkable here), real host MSAA 4x (rewrite of the MSAA grid), or lighting at guest resolution.
- D License test 1 (31/12): night in the xenos reference too (sky, fog, lit windows, fire) → the dark look alone = no native defect; xenos draws the geometry black, misses trees/containers → ✗ oracle for object lighting. Smoke and sky/fog: fixed (table above); foreground lit natively, ✗ console footage to judge it.
- Trials Evolution FPS (31/12, D License start view, RADV Renoir 1152x672, `DASH_NGPU_GPUPROF=0 DASH_NGPU_DIAG=1`): 25.5 → 31.0 images/s, gas 21.0 → 23.8 (1 run each, noise ±2). Not GPU-bound (`gpu_busy_percent` 32 %, ~13 ms GPU); guest « Render » thread at 99 % = spin in WaitFence `82593818` → poll `8258D128`; critical path = renderer thread (33 ms calls + 6 ms EndFrame/idle per frame, ~2600 calls). Fixed: page-table readback (560 000 texels/frame) copied by tiled runs (8 → 3.5 ms), EDRAM memo keyed on tile version instead of exact viewport height (~4 ms), PM4 `split_draws` 300 (export wait 10.8 → 7 ms). Then export consumed on the GPU (→ `ngpu_core.md`, same view, stationary, 3 runs each, renderer frame = calls + EndFrame + idle): 33.0 ms with `DASH_NGPU_EXPORT_SYNC=1` → 29.7 ms (submit waits 9.5 → 3.3 ms); readback flush rows converted whole (1555 page table, `Row1555`): renderer thread self time 20 → 5 %. Measured, no gain (noise ±1 ms): one-pass raw fetch upload (kept); copy-back without blocking on the previous frame's fence, retry settling that frame only (both reverted: every retry reads exports of the current frame). 60 images/s (16.7 ms) ✗ reached: renderer thread alone = 18-23 ms CPU per frame (`CLOCK_THREAD_CPUTIME_ID`, ~2600 calls, ~7 µs each), + 3.5 ms retry drains (texture `1D162000` 4096x4096 DXT4_5 = virtual texture atlas written by export; needs a GPU detile upload), + 2.7 ms idle. `?` next: record Vulkan commands on several threads, PGO/LTO of the host library (✗ tried). Trials Fusion, same change (1024x608, start of a Training race, 2 alternated runs each): standing ~29 images/s vs ~24 with `DASH_NGPU_EXPORT_SYNC=1` (default runs spread 26-29), gas 15-17 both, rendering identical.
- Page table: base + mips (11 MB) uploaded again at each change.
- HUD speed stays 0 `?`; rare SIGSEGV while the race loads (not reproduced, 5 runs); small blue box under the title logo.
- ✗ Deck; AppImage; 2 PS `33753D4E`, `9BC808A0` never translated as pak variants; outdoor terrain not judged varied.
- ✗ `premiere`/`squelette` and other PM4 games not re-run since the rect/MSAA fixes.

## Bench

- Session: `python3 tools/radv.py sess start <n> --data <data with games.toml>`, `sess pad <n> …`, `sess shot|cpu|grep|stop <n>`. Game = 2nd process (`xdgame`: send `attach` again; log `<cache>/bin/logs/xdgame_NNN.log`, stderr = `out.log`). ⚠ `sess stop` EVERY session (leftovers = 3x slower).
- Route: `tools/trials_route.sh` (`--keep`; `XD_ROUTE_SETTLE`, `XD_ROUTE_TRACK`, `XD_ROUTE_ROOT`; ~3 min). Gas = `sess pad <n> axis:rt:32767`, `back` = restart track. Other track, reliable: route (Training 1), then `start wait:2 down:0.3 wait:1` ×5 `a wait:3 a wait:25`, `down:0.3 wait:2` (Dirt Derby), `a wait:8 a wait:8`.
- A/B of generic fixups: `tools/fixup_ab.py <route.sh> [--only …]` (1 line in `FIXUPS` per new fixup). Trials: `RB16` and `STENCILFACESWAP` essential, `RECTPIVOT` within noise.

## Diagnostics

- Frame: `XD_PM4_LOGSWAP_FILE=<f>` (touch = log draws/copies of next swap), `XD_PM4_LOGSWAP=N`, `DASH_NGPU_RESOLVEDUMP_FILE` + `_DIR` (`_RAW=1`), `DASH_NGPU_DRAWTEX=100000` (`_NZ=1`, `_VERTS=1|2`), `DASH_NGPU_RESOLVELOG`, `DASH_NGPU_BINDLOG=<vs key>`, `DASH_NGPU_GPUPROF=1`, `DASH_NGPU_DIAG=1`, `DASH_NGPU_STATS=1`.
- Shaders: `DASH_NGPU_SKIPVS`/`ONLYVS`/`DUMPVC=<low 32 bits of VS key>`, `DASH_NGPU_DUMPPC`, `DASH_NGPU_SPVDUMP=<dir>`, `DASH_NGPU_SHADEROVR=<key16>:<f.spv>`, `DASH_NGPU_VFLOG=1`, `XD_FETCHOPS=1`.
- State: `DASH_NGPU_NODEPTHTEST`, `NOSTENCIL`, `STENCILDUMP`, `TEXSTAT=<phys>` (`_DIR`), `XD_PM4_TABLELOG`, `XD_PM4_READBACK_LOG=1`.
- Guest: `XD_IOTRACE=1` (file opens/reads, thread names), `XD_READTRACE=1|2` (who reads a resolve), `XD_WRITETRACE=<phys>:<size>`, `XD_MEMDUMP=<trigger file>`, `tools/stacksample.c`. Validation: `--env VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation`.

## `XD_GPU_SINK=1` (oracle only)

Command-processor events (`NativeCommandSink`, `librtgpu-xenos.so`, ✗ shipped): VS keys matched by `MaskedUcodeKey` (D3D rewrites vfetch). Superseded by the PM4 path for rendering.

## Game sign-in hand-over (13/12)

`LaunchGame` writes `session.txt` (`HandOverSignIn`; ✓ Deck logs 27/12, game and way back: `[session] lue`, replayed `XamUserLogon` 0 in 273-425 ms; `dash_launch` cvar = no guest thread → hands over nobody). Title settings write: `NotifyTitleLoaded` (`dash_xam_redirect.cpp`) waits XGI entry `81BFBB10`, title heap `sub_818BAFE8`, then `sub_81894848(0x80000002,0,0)` before title imports are released (else title id 0 → `0x65B`). ✓ bench, ✗ Deck.

## XBLA, D3D-hook path (superseded by PM4)

`fusion-21256` experimental (13 roles < .85): shaders reach the GPU only at draw (`GpuLoadShaders` `82225058`, `DrawVertices` `8222FDF8`, `SetVertexShader` `82221AB0`), so hooks see no shader → black. Missing: refs 20158/21256, configurable shadow, `UplayBrowser.xex`, Bink, DLC; Dashboard doesn't show `reason`. Trials fork (own renderer): skinning = xenosrecomp 0015.
