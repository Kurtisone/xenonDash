# Games: library, recipes, on-demand recompilation

13604: folder scan → native recompile on 1st launch (cache) → launch (`ngpu_core`) → return. ✗ emulation: not rendered = refusal with diagnostic. 0 game/shader/generated file in repo. Narrative: `historique/jeux.md`.

## Flow

AppImage → `~/XenonDash/Games` (`XENONDASH_GAMES_DIR`, `--games-dir`) → `game_library.py init`+`scan` at boot (>4 s in background; auto under AppImage `XENONDASH_AUTOSCAN=1` or `--dash_library_scan`); F6 rescan, F5 list → My Xbox / Game Library tiles → Play: no cache → detached build (`progress.json`, step n/8), ✗ auto-launch: toast « prêt » (`ready_seq`; build ended while Dashboard closed → toast/box at `ResumeBuild`), game return relaunches `$APPIMAGE`. Refusal (`supported=false`+`reason`) / failure (disk, toolchain): message, imports → `E_FAIL`.

| file | role |
|---|---|
| `common/src/dash_launch.cpp` | registry, `LaunchGame`, `Resolve()`, `XamLoaderGetMediaInfoEx`, `BuildStatePath`/`ResumeBuild` |
| `dash_content.cpp` | aggregate enumerator (512 B) |
| `dash_achievements.cpp` | `AllTitles()` + library games |
| `dash_xam_hud_ui.cpp` | build dialogs (N5) |
| `tools/{xcontainer,game_library,recipe_build,gen_title_xam_imports}.py` | formats, inventory, build, title-mode XAM routing |

Registry: `games.toml` (manual, priority) then `games.auto.toml` (`--dash_library_toml`, `XENONDASH_LIBRARY_TOML`, default `${XDG_DATA_HOME:-~/.local/share}/xenondash/library/`), cache date+size. Never launched: added in memory to `FFFE07D1.gpd` (0 achievements, icon `XamReadTile(Ex)` 1); dates `<profil>/library_played.txt`; ✗ GPD write.

## 13604 hub "Play Game"

- `XamLoaderGetMediaInfoEx` (stub → hub gave up; `92236178 922447F8 92244748 923133E0`): out a=media type (1 game disc, 0 none), b=TitleID, c=0; ret 0 (inferred; c=-2 → "no game").
- Play → `XamLoaderLaunchTitleEx(NULL,12)` = "disc" → `Resolve()` → `LaunchGame`.
- Game Library: needs title record created by `CLoaderTask` for `XamContentAggregateCreateEnumerator` items type {4000,5000,7000,80000,D0000}, bits0-1 of +506 zero; reads 512 B (zero-fill). All = D0000 (7000 removed Skate icons, cause ?).
- Hub stays black after LaunchTitle → immediate Dashboard relaunch, state `~/.local/share/xenondash/current_build.json` (pid, cache | refusal 1×); `ResumeBuild`. F5: same process.
- Native: ✗ ImGui → Xbox dialog. `dash_auto_disc` removed.
- Method: gdb batch, non-blocking breakpoint on 353 `__imp__X*` (`dash_init.cpp`), log r3..r6.
- Game Library = native code (not Lua): `Arcade::CTitleSelectorScene` (`arcade.xzp`), code `92296000-922AF000`; singleton `9297A4F0` (1264 B); `CLoaderTask` vtable `92024D3C`, created only by `sub_922A4210`, states `sub_922A9F40`; sources disc (`922A47D8`, source 4) and content cache (`929705D8`); empty list = uninitialized stack buffer (`sub_92242C00`, sp+96); filter `922ADBF8`: `E0000` only if TitleID `584E07D1`, type 2 only `584E07D1`/`D2`; played titles = decorate existing record (+304), don't create one.

## Formats (content-based detection)

| fmt | recognition |
|---|---|
| `dir` | `default.xex` (any case) |
| `xex` | `XEX2` (data alongside) |
| `xdvdfs` | `MICROSOFT*XBOX*MEDIA` sector 32 at 0, `0FD90000`(XGD2), `02080000`(XGD3), `18300000`(XGD1), `FB20`, `20600`(OG); targeted read |
| `stfs` | `LIVE/PIRS/CON ` + descriptor |
| `god` | `LIVE/PIRS` SVOD (byte `3A9`=1) + `.data/Data0000…` → rebuilt XDVDFS |
| `tree` | `<TitleID>/<type>/<paquet>`, recursive |

STFS: hash every 170 blocks (L0), 28900, 4913000; 1 block/table LIVE/PIRS (bit0 `37B`), 2 CON; rejects absolute paths/`..`. SVOD: `DataNNNN` = 1 master hash + 203×(1+204 blocks 4096); volume sector 32, offsets 2000, 1000, then ISO list.
Identity: XEX2 (TitleID, MediaID, version); name/icon XDBF `0x8000` via `rexglue dump-xex` (`XD_REXGLUE`) | `xexinfo` (`XD_XEXINFO`) | STFS/GOD header | `Titre <ID>`.

```
xcontainer.py info <p> [--fast] | list <p> [--json] | cat <p> <f> | extract <p> <dst>   # marker .extracted.ok
game_library.py init [--dir] | scan [--dir --out --force --json] | list [--out --json]
```
Scan: → `library/`; depth 8, links followed, hidden ignored; 1 game/TitleID (max version then dir,xex,xdvdfs/god,stfs; rest `alternates`); `not_games` (saves, DLC, profiles, themes, updates `B0000`/`default.xexp`, `default.xbe`, module, `FFFExxxx`); `errors`/`unrecognized` non-fatal; cache (path,size,mtime) 144 sources 1.3 s / 0.14 s. Outputs `games.auto.toml`, `library.json` (schema 1: games, not_games, errors, unrecognized, sources), `icons/<ID>.png` (`icon_oversize` >16 KB), `icons/.cache/`.
```toml
library = true
[game.45410813]
name = "skate."
recipe = "/abs/source"      # dir, default.xex, ISO, STFS, GOD header
type = "arcade"             # arcade | demo(80000) | xna(E0000)
icon = "/abs/icons/45410813.png"   # + format, media_id, version (info)
```
Limits: ISO/GOD/CON validated on synthetic only (LIVE/PIRS: 1 real); SVOD 2000 unverified; ✗ decryption, multi-disc, `.iso.0`, OG Xbox launch.

## Recipes (`games/<ID>/`) + `recipe_build.py`

Skate `games/45410813/`: `recipe.toml` (schema 1: `[[xex]] version, media_id, sha256_image`=LOCK; `[codegen] [shaders] [render] mode="native" [build] min_ram_gb,min_disk_gb,arch_flags,estimate_minutes [bootstrap]`), `functions.toml`, `runtime.toml`, `d3d_profile.toml` (`[device][functions][constants][null_gpu][profile][runtime]` → `d3d_profile.generated.h`, `d3d_hooks.generated.inc`, 1 `REX_HOOK_RAW`/`[[hook]]`), `src/`, `native/{front,null_gpu}.cpp`, `tools/` (shaders from `.big`).

`recipe_build.py identify|build|status|launch-info|clean <src> [--generic]` (build `--force --stages --jobs`).
Stages: identify → prepare → extract → scaffold (`templates/game/`) → codegen → shaders (`shader_cache.cpp`) → compile (`-march=x86-64-v2`, j=min(cores, RAM/2.2 GB)) → bootstrap (Xvfb+lavapipe). ✗ `--container`.
Cache `$XDG_DATA_HOME/xenondash/games/<ID>/<clé>/{project,shaders,bin,build.ok,progress.json,*.log,stamps}`; key = SHA-256(XEX image, schema, codegen fingerprint, `[codegen]`+files) (✗ XenosRecomp since 11/12: translator fix = same cache, `Build.ok` + stamp `shaders` → shaders+compile ~2 min, was new key = full codegen ~50 min Deck). Hooks/facade → ✗ re-codegen.
Times (Ryzen 5 5500U ≈ Deck class; KA 12/26): first build 1200 s = codegen 620 (3 passes ≈ 200 s, single thread, load 1.3/12) + shaders 85 + compile 455; rebuild w/ new shaders 99 s; Skate 940 s. Codegen passes = 17 → 2 → 0 continuations (layers); closure by branch scan from continuation blocks (b/bc LK=0, outside block, not a function start) predicts the 2 real ones + 5 false positives (Trials, 11/12) ✗ kept; ? rexglue emitting the full list in one pass.
Codegen pass Trials (55 523 fn): 134 s → 40 s, output byte-identical (461 files unchanged): `phases::Register` called `addFunction` ~55 000× with per-add `notifyFunctionAdded` (scan of the whole graph, quadratic, 95 s) → `begin/flushDeferredAddNotifications` around Register (as GapFill). Remaining per pass: Discover 29 s, Write 10 s, rest <1 s. Changes `runtime_codegen` fingerprint → every game cache codegen'd once more.
Purge (`purge_old_caches`, under `build.lock`, at build start and success): keeps `XD_KEEP_CACHES` (2) keys incl. current + newest unfinished key (no `build.ok`); before 11/12 unfinished keys never purged (KA Deck: 8 × 0.8 GB). Game logs `bin/logs/<exe>_NNN.log`: `prune_game_logs` at `launch-info`, 3 runs ≤ `XD_GAME_LOG_MB` (256), newest truncated (head kept). ⚠ runtime log unbounded: `InvalidFunctionTrap` (`runtime/src/system/function_dispatcher.cpp`) logs backtrace on every call (KA 574 MB/run); bounding it changes the `--codegen` fingerprint (full re-codegen of every game) → batch with next codegen change.
`launch-info` generic, not built: cached `d3d_match` report (`analysis/<image>-<sig_rev>.json`) unsupported → `supported=false` + `reason`, no build (except `XD_ALLOW_UNSUPPORTED`).
Skate ref: key `d86199b86b4ee9d2`, image `5b7c7cf4a9c2dafe55b13aaa1d91b5930aafbb94b5effc852ed8ac3f84196fb9` (0.0.0.3, `21D6D331`), 348 shaders (`shader_cache.cpp` `06880cfb8e8c044d1bab59f16db8544f35a0b1f786d0b7edcbab4e2f89e59553` = Skate1Native), cache ~600 MB, cold 12 min (codegen 124 s, shaders 197, compile 357, boot 43), 20-70 s after hooks, RAM 5.8 GB, 40-50 fps lavapipe.
Skate facade (port of Skate1Native `81805f51`): `native_gpu::Core`, `StaticShaderProvider`, D3D rendered at Swap per thread, `native_gpu_aspect/render_scale`, presentation `vk_backend`.

Null GPU (`null_gpu.cpp`): publishes `*(dev+10896)`=`dev+10908` + 60 Hz vblank.

| | 6770 | Skate (XDK 5632) |
|---|---|---|
| WaitFence | `9212A418` | `82CB11C0` |
| WaitDrain (+60) | `92129788` | `82CB0060` |
| WaitSecond (+4) | `921296F0` | `82CAFF88` |
| Vblank | `92121210` | `82CCB758` |

Same `+10896/+10908`; beyond ≠ (14884/14876) → per-game table.

## Generic (no recipe)

Recipe if XEX locked, else `games/_generic/` (`--generic`, `XD_GENERIC=1`; `XD_MIN_DISK_GB`). scaffold (`d3d_match.py` → `gen/`), codegen (`codegen_loop.py`), shaders (`_generic/tools/scan_shaders.py`), compile (stubs for unknown imports), bootstrap. `identify`: `mode supported reason xdk static_libraries d3d{found,missing,weak,offsets,layout,optional_missing,offset_sources} extra_modules generic_supported/reason`.

**d3d_match** `match|analyze <xex|image> [--exclude F] | compare <xex> <profile> | learn`:
- loose/tight PPC tokens; signatures `tools/d3d_signatures/*.json` ← `references.toml` (tokens, consts, imports, device fields, relations `after_end/after/callee_of`); 5-gram candidates over `.pdata` + 14 tokens; mean score, checks (`VdSwap`), uniqueness, margin.
- REQUIRED (11): DrawVertices DrawIndexedVertices Clear Resolve Swap CreateVS/PS VblankHandler WaitFence WaitDrain WaitSecond. OPTIONAL: Begin/EndVertices BeginTiling GpuBeginShaderConstantF4. Offsets: vertex_shader pixel_shader index_buffer fence_ptr fence_value drain_ptr_word second_word fetch_* reg_surface_info reg_copy_dest_base.
- `D3DDevice` captured at runtime (r3 of 1st hook, validated 2×).
- supported = 11 required ≥0.85 + offsets VS/PS/index+4 null GPU. Layout → `ngpu_core/src/device_layout.h` (canonicalized). Family `experimental` (`fusion-21256`): refused unless `XD_ALLOW_UNSUPPORTED=1`. ✗ lower threshold.
- Families: `skate-5632` `dash-6770`(6132) `dash-13604` `kinect-4802` `kinect-11775` `crt-13604` `crt-17559` (setjmp) `fusion-21256` (11/12: Kurtisone's addresses from the Trials fork (native_port doc, « D3D entry points » table), `git blame` = Kurtisone only; Swap `826CB050` = callee of public `826CB7B8` calling `VdSwap`, Vblank `826CA188` = type 0 of interrupt callback `826C3270`; experimental). Families of 2/12 (D3D, fibers) removed: TekRantGaming-authored addresses (e.g. `frame_stats.cpp`) ✗ reused; XAPI fibers family ✗.

**Facade** `_generic/native/{front,null_gpu}.cpp`, `src/` GenericApp; driven by `gen/*.generated.*`. Vs Skate: ✗ widened image/UI list, scale 1, generated Swap, `Layout()`. Missing shader: log, draw skipped, microcode written.

**Codegen**: unresolved branches, fn by pointer (`find_ptr_funcs.py`+`filter_inside.py`), funclets, hooks, setjmp/longjmp (thunk `b setjmp` resolved at call: `ppc_setjmp` in caller frame), `dcbz` = 128 B like `dcbz128`, `REX_STUB_RETURN`. `func_discover.py` outside `.pdata`: `data`, `code` (noisy 70/1045, filtered), `data-in`; ⚠ never an import thunk (`img.thunks`): Skate crashed (13 thunks e.g. `8305822C`, recursion `82E5B328/468`). Off by default: `XD_CODEGEN_BISECT=1` (`max_iter` 14), `XD_BOOT_COLLECT=1`, `XD_BOOT_LOOPS`(12). `failure.json`.
Limit: fn by pointer invisible → "Call to invalid or unregistered function" → `games/<ID>/missing_functions.toml` (user cache), rebuild (~3 min/address). E.g. Skate without list: `82BEB578`.
**Shaders**: containers `102A11xx` (header 24) in files+image; ✗ RefPack/zlib decompression; ✓ `.pak` (u32 `12345678`, start, n; 17 B/entry hash,csize,usize,flag 4=`LZX!`/0=raw,off; chunks `FF usize16BE csize16BE`, one LZX stream, window 128 KB = 34 slots, 32 KB frames) decoded in pure Python (`scan_shaders.py`: paks ≤ 16 MB or named `shader`; Trials Fusion `data_shaders.pak` 30 → 421 containers, 2 s). XenosRecomp silently drops a shader dxc refuses (0012): `sans location` warning = (usage,index) missing from `USAGE_LOCATIONS` + `ngpu_core/src/renderer.cpp` (Position 4 = 22, Trials Fusion 11 VS incl. the 6 of first play). Last refused (11/12/26): PS `9BC808A072F636AC` `unknown type name 'r1'`. Missing: `not in the shader cache … draw skipped` + `missing_shaders/*.bin` → rebuild. Cache depends on rev. of `d3d_match`, signatures, `codegen_loop`.

| XEX | XDK D3D9 | roles ≥0.85 | vs/ib/fence | verdict |
|---|---|---|---|---|
| Skate | 5632 | 16/16 | 12688/12428/10896 | ✓ |
| Dash 6770 | 6132.4 | 15/16 (BeginTiling .77) | same | refused (own facade) |
| Kinect Adventures! 4D5308ED | 11775.3 | 16/16 | 12872/12612/10896 | ✓ |
| Dash 13604 | 20158 | 11/11 required (2/12; also without family `dash-13604`) | 12872/12612/10896 | ✓ matcher (own facade) |
| Dash 17559 | 17559 | 5/16 | 13072/12812/11024 | refused |
| Trials Fusion | 21256 | 11/11 required (11/12, `fusion-21256`: Clear ResolveInner Swap Vblank; without it Vblank .58) | 13072/12812/11024 | refused (experimental) |

Addresses: 6770 (14/14) Begin/End `925CC6B8/925CCB58`, CreateVS/PS `9212EE10/9212ED00`, SetVS/PS `9212E7E8/9212E4E8`, SetTexture `92123F20`, Set{V,P}ConstF `9212E2D8/9212E3C0`, Swap `92121950` (public `92121EE8`, `front6770`), Vblank `92121210`, waits `9212A418/92129788/921296F0`. setjmp/longjmp: 13604 `9288D320/9288CEF0`, 17559 `9291C760/9291C330`, Trials `82BC4F60/82BC5520`. Skate Swap `82CCBE98`, Create wrappers `82CC1078/82CC0EE8`, ctors `82CC1038/82CC0EB0`. Late XDKs: scores .7-.97 unreliable.
Skate generic: 115154 fn (10476 by ptr), 177 shaders (recipe 348), device `40002200`, 1280x720, ~17 min.

**Title mode = every generic title** (`xam_title_wanted`, `XD_XAM=0` to disable): sign-in, Guide, boxes, saves come from XAM; Dashboard session replayed (`session.txt`). HLE only signs user 0 and `XamShowSigninUI` is a no-op (Trials Fusion with a 2nd pad). ⚠ saves move: HLE = `~/.local/share/xdgame/<XUID>/<title>/`, XAM = `<Dashboard data>/Content/<XUID>/<title>/` (✗ migration).
**Kinect Adventures!**: generic ✓ intro, "play space", copyright in title mode (XAM in-process; `XD_XAM`). Menu waits for tracked player (real|replay `rec4`). Open: overlapping texts, 2 NUI shaders rejected by DXC. ⚠ internal `Resolve`, paced audio, up-to-date runtime.

**Fusion: native PM4 reader (`XD_PM4=1`, pure native, ✗ plugin xenos ✗ command processor)**: replaces the sink path below as the target (sink = measurement oracle). Runtime (`xboxkrnl_video.cpp`, no GPU plugin): `VdInitializeRingBuffer`/`VdEnableRingBufferRPtrWriteBack` kept (`GetNativeRingInfo`: ring phys `1FC9B000`, 8192 words = 1<<(log2+3) bytes) + host MMIO range `0x7FC80000` registered at ring init (`GetNativeGpuRegister(0x1C5)` = CP_RB_WPTR in words; ⚠ without the range the store is lost, window stays 0). `games/_generic/native/pm4_reader.cpp`: thread polls WPTR, decodes type0/1/2/3 + INDIRECT_BUFFER, regs[] (SET_CONSTANT 0x2D, SET_CONSTANT2 0x55 / SET_SHADER_CONSTANTS 0x56 = reg index `& 0xFFFF` then values, LOAD_ALU_CONSTANT 0x2F, IM_LOAD 0x27, IM_LOAD_IMMEDIATE 0x2B = ucode inline after 2 words, DRAW_INDX 0x22/DRAW_INDX_2 0x36, copy = RB_MODECONTROL(0x2208)&7 == 6, XE_SWAP 0x64). ✓ measured (Trials Fusion, lavapipe, 60 s): 89 029 draws, 2 502 copies, 2 377 swaps, 21 861 draws with both shaders in cache (IM_LOAD by address, VS via masked key), 67 156 draws with INLINE shaders of only 5 distinct unknown keys (vs 1E6883FC… 27 w, B6C9863F… 24 w, AB1E8613… 15 w, BFFD2CE8… 27 w, ps A4A965C1… 9 w = clears / rect lists / point lists in window coords, `PA_CL_VTE_CNTL` 0x300). ⚠ ring/IB memory is reused by D3D once the fence is published: fake fence loop (`null_gpu.cpp`) still publishes at once → race; target = fence/rptr driven by the stream (EVENT_WRITE_SHD 0x58: `*addr = value`, endian = addr&3; MEM_WRITE 0x3D; INTERRUPT 0x54 → vblank thread). ✗ to do: (1) synthetic containers for the 5 inline shaders (header 0x24 + Shader + VertexShader fields + microcode as physical part; interpolators = TexCoord k per export register; `constantTableOffset` 0 allowed; vfetch absent from header → `xeRawVertexFetch` under `XENOS_RECOMP_NGPU`) dumped to `missing_shaders/`, registered in `g_containers` at load; (2) regs → canonical state (`Pm4WriteReg` model in `native_gpu/src/front_profile.cpp`), draw/copy/swap → `Frame` (hooked D3D recording off); (3) fence from stream; (4) shipping/AppImage (✗ plugin needed).
**Fusion PM4 mode is automatic** (no env): `d3d_match.analyze` → `pm4_supported` = experimental family (`fusion-21256`) + no missing required role + fence offsets read; `recipe_build.scaffold_generic` then accepts the game (verdict `supported` stays false, `identify` reports supported + `mode_note`), writes `xd_mode.generated.h` (`kXdPm4Default`), translates shaders with the native extension (`XENOS_RECOMP_NGPU`, stamp `n`). `XdFrontPm4Mode()`: `XD_PM4=1` forces, `XD_PM4=0` forces the D3D hooks, else `kXdPm4Default`. `XD_NGPU_SHADERS=1` still forces the extension. ✓ `kTex_DXT5A` (59) decompressed to R8 (`ExpandDXT5A`): fonts, `Press START` text drawn (capture looked at, lavapipe, no env var). ✓ `k_1_5_5_5` (3) expanded to RGBA8 (`Expand1555`). ✓ Linear 3D textures (`UntileTexture3D`: rows 256 B, slices 32 rows): Fusion grading LUT 16x16x16 `k_8_8_8_8` was skipped → 512x32 LUT and whole race image white (measured, surfaces dumped). G-buffer draws enable 4 targets with `RB_COLOR2/3_INFO` = 0 → same surface attached twice (invalid Vulkan, RT0 and HDR all zero) → list now stops at the first duplicate. `?` race scene not yet captured after this fix. ⚠ Intermittent SIGSEGV while the race loads (truncated core, cause `?`). ✓ Presentation: `VkPresentPacked` copies the core image (1024x608) into the top-left of the 1280x720 backbuffer; `VkPresent` now blits only that region (`g.blit_w/h`) over the window (before: image small in the top-left corner; captured both ways, Xvfb needs `MESA_VK_WSI_PRESENT_MODE=immediate` + a copy of `Xvfb_screen0` taken while the game runs). `recipe_rev` now covers `native_gpu/src` (a `vk_backend.cpp` change did not rebuild cached games). Shipping: the generic project copies `games/_generic/native/` whole (AppImage needs nothing more; ✗ not tried on the Deck).
**Fusion PM4 state (`XD_PM4=1` + `XD_NGPU_SHADERS=1` at build)**: ✓ synthetic containers (`BuildContainer` in `pm4_reader.cpp`; inline shaders dumped to `missing_shaders/`, translated with `XENOS_RECOMP_NGPU=1`, loop play → rebuild; 4-8 inline shaders after 2 loops) → 99.99 % of draws have both shaders in cache; ✗ PS `33753D4E…`, `9BC808A0…` refused by XenosRecomp (`unknown type name 'r1'`, statements outside `main`, 12 draws/88 566). ✓ regs → canonical state (`Pm4Snapshot` in `front.cpp`), draw (`XdFrontPm4Draw`: RB_MODECONTROL 4/5, DMA indices from DRAW_INDX, VS physical = literal bytes + microcode), copy (`XdFrontPm4Copy`, RB_COPY_CONTROL 0x2318), swap (`XdFrontPm4Swap` → renderer thread); D3D hooks (`XdFrontOnCall`, swap) off in pm4 mode. ✓ capture looked at (lavapipe): RedLynx/Ubisoft logo (frame 300) and loading screen with spinner (frame 890), 99.6 % non-black. EVENT_WRITE_SHD/MEM_WRITE/rptr writeback executed by the reader (fence block written = expected); fake fence loop kept (gating it off did not change the stall). (was frozen, see « Fusion freeze »): after ~1177 swaps (~20 s, loading screen) the game stops submitting (WPTR constant, 300 s watched); thread 113 spins in guest `sub_82265DC0` (software queue, caller `sub_82208A78`), other threads in `NtWaitForSingleObjectEx`; cause ? unmeasured (CPU-side loading wait vs GPU-written value). Also ✗: activation by family/profile instead of env, AppImage shipping, 0x55 unknown opcodes 0x45/0x48 ignored.
**Fusion freeze = guest fiber switch, not GPU** (same with and without `XD_PM4`; measured gdb: thread `Prepare (F8003A…)` 100 % CPU in `sub_82265DC0` list loop `82265F74` with `r25=0` → `[0+56]` = zeros, never reaches sentinel). Chain: `sub_822564A8` (game frame) → `82208A78` → `8220B858` → `82265DC0` (queue pump) → queued item `sub_827AE3C8` → `827AD5E0` → `827AD388`→`82B40010` / game fiber switch `sub_82B48D10` (saves ctx at `[[r13+256]+356]`+240.., reloads target `r3`, ends with `__imp__KeSetCurrentStackPointers`; entry thunk `82B48D00`). Recompiled, the jump to `KeSetCurrentStackPointers` is a C++ call + `return` → control returns on the CALLER'S host stack with r1/r14..r31 already the target's: NEW fiber context (regs 0, r1 `70EB00xx`, LR `827AD398`) → epilogue reloads zeros. Watch: hardware watchpoint on `ctx.r25` (ctx = rdi at fn entry, r25 at +0xC8; r3 +0, r10 +0x50, r11 +0x58, 8 bytes/reg) fired in `82B48D10`. Same defect already fixed for XAM (`dashboards/2.0.13604.0/src_xam_patch/xam_fiber_switch.cpp`: ucontext host fiber per guest fiber, new fiber = host fiber calling the start trampoline with loaded guest ctx). ✓ FIXED generically in the runtime (`KeSetCurrentStackPointers_entry`, `xboxkrnl_threading.cpp`, opt-in `rex::kernel::xboxkrnl::EnableHostFiberSwitch(true)` from `XdFrontStart`; ✗ Dashboard: XAM keeps its own patch): host ucontext stack per guest fiber (mmap + guard page); suspended fiber key = its guest r1 when it leaves (target reloads exactly that value in r3 on resume); unknown key = new fiber → host fiber calling the already-loaded guest LR (SDK start trampoline `82B48D00`, never returns); owner-thread / active guards fall back to guest-only switch with WARN. ⚠ XAM's own switch (`xam_fiber_switch.cpp`) calls it too: it must suppress the generic one (`SuppressHostFiberSwitch`), else double stack switch → XAM bugcheck at boot in title mode (`Unregistered call to 0x0001FE80`). Measured Fusion (lavapipe, `XD_PM4=1`): no freeze, 180 s: 6.4 M packets, 361 k draws, 3334 swaps (before: stuck at 1177 swaps / 42 k draws); frame 2500 = menu background (skyline + bike) rendered, ✓ upper black half FIXED: scene = 512x304 target (pitch 560, color base `0x214`) resolved to `1C22E000`, stretched ×2 by the final quad; the game clears color then a 4x-MSAA depth (`surf 04020118`, depth base `0x214` = color base) before the scene → `Renderer::TrackEdram` « color target overwritten by another surface » cleared the color tiles to 0 → top 160 of 304 rows black (measured: skipping that clear restored the full title screen). `DrawCall::keep_edram_color` (set by the generic front only; Dashboard/dashnui unchanged) skips that clear. Capture looked at: full `Trials Fusion` title screen (logo, skyline, rider); ⚠ remaining: a small blue box under the logo (text/prompt not drawn ? unmeasured). Diagnostics: `XD_PM4_LOGSWAP=N` logs every draw/copy state of swap N (`pm4draw`/`pm4copy`).
**Fusion: command-stream path (`XD_GPU_SINK=1`)**: device shadow never holds shaders (`SetVertexShader` only with 0, `SetPixelShader` never on a track; shaders+constants via `SET_SHADER_CONSTANTS` 0x56) → D3D hooks cannot describe a draw (black screen, `draw without a bound shader` ×10⁴; 0 shader object in 64 KB of device; device address varies per run = not the device). Path: `generic_app.h` `gpu_plugin="xenos"` when `XD_GPU_SINK=1` (else cleared) + `librexgpu-xenos.so` next to the exe (✗ shipped by recipe yet) + `front.cpp` `InstallCommandSink()` (dlopen NOLOAD + `rex_gpu_set_native_command_sink`; runtime already has `NativeCommandSink`, sites `command_processor.cpp` draw/copy/swap). ✓ measured (local, lavapipe): events arrive (swap 1024×608 front `1F830000`); CP `vs_hash`/`ps_hash` = XXH3_64 of BE ucode = cache key (PS and D3D-internal shaders direct). VS of the game: D3D rewrites vfetch at load → CP hash ≠ container hash; `MaskedUcodeKey` (CF exec blocks parsed, fetch triples zeroed) registered at `OnShaderCreate` (`g_vs_masked`) → `SinkKey` attaches (2/54 draws frame 1, 204/2244 by swap 121, remaining unknown = internal shaders). Unknown: internal D3D shaders (vs B6C9863F… 24 w, 1E6883FC… 27 w, AB1E8613… 15 w, BFFD2CE8… 27 w; ps A4A965C1… 9 w): ✗ in data → need synthetic container from CP ucode (renderer wants `Shader::Element` from container) or XEX-image ucode scan. ✗ not done: sink → `Frame` (canonical state from register file: consts 0x4000 VS/0x4400 PS/fetch 0x4800/bool 0x4900/loop 0x4908, groups `kRegisterGroups`; model `native_gpu/src/front_profile.cpp` `Pm4WriteReg`/`Pm4Draw`/`Pm4Copy`), return true (skip emulated), 2 windows (plugin presenter + ngpu surface), plugin shipping/AppImage.
**Trials Fusion XBLA**: refused, family `fusion-21256` experimental (measurements below with the 2/12 family) (13 roles <.85, shadow ≠: vs 13072, ib 12812, `vertex_constants_slot` -304). `XD_ALLOW_UNSUPPORTED=1`: 58674 fn, compiles, device `40852680`, 1024x608 BLACK (`draw without a bound shader in the device shadow`); lead `GpuLoadShaders` ?. Missing: refs 20158/21256, configurable shadow, XAPI fibers, 61/253 fn by ptr, `UplayBrowser.xex`, Bink, DLC; Dashboard doesn't show `reason`. Trials fork 17/11, 11/12 (own native renderer, ✓ track 60 FPS RADV): skinning `c#+a0` → XenosRecomp 0015 here; render thread frames behind the game → CPU-refilled staging textures read late (page copies `BCFF66D9` wrote the next page) → fixed there by copying export draws' 2D textures at record time; same hazard possible in `_generic/native/front.cpp` (Swap → 1-deep queue, render thread reads guest memory later): ✗ measured, no generic title here exercises it.
- `.pdata`: pairs (start, `>>8 & 0x3FFFFF` = instruction count), already fully exploited by rexglue; `.reloc` absent from decoded image; pure Skate: 44 missing entries (32 `switch` bases, 8 `{end, parent}`). ⚠ Trials fork: reuse only lines `git blame` attributes to Kurtisone (TekRantGaming unlicensed).

## Licence

`XamContentGetLicenseMask` (`dash_library.cpp`, strong hook, bypasses hosted XAM) = 1 (full game) for every title (user decision 13/12: extracted folders carry no licence header); `REX_LICENSE_MASK=0` → trial. ✗ verified in a game. `recipe_rev` covers `common/` (hook change → cached games relink, no codegen).

## AppImage / e2e

⚠ AppImage mount path changes per launch: game CMake cache keeps stale `pkg-config` → relink fails `PkgConfig::LIBUSB … not found` → `recipe_build.py` purges `PKG_CONFIG_EXECUTABLE/__pkg_config*/LIBUSB*/pkgcfg_lib_*` (`-U`) each configure (✓ reproduced, Deck ?).

AppImage 49.9 MB as measured before toolchain (19.8 `--no-build-tools`); current → `technique.md`. `usr/share/xenondash/`: `tools/*.py d3d_signatures templates xexinfo games/ ngpu_core native_gpu common cmake`, `out/runtime/stage`, XenosRecomp (+`shader_common.h` else SIGSEGV), `libdxcompiler/libdxil`; `TOOLS_DIRS/ROOT_DIRS`. AppRun: link `~/.local/share/xenondash/runtime-<v>` = `XENONDASH_ROOT` (stable paths), `XD_XENOSRECOMP`. Host outside embedded toolchain: python ≥3.11, clang, cmake, ninja, 40 GB.
- `dashboards/2.0.13604.0/e2e_jeux.sh`: Xvfb :94, temp HOME, `taskset` 6; `E2E_{GAME (requis),OUT,HOME,DISPLAY,CACHE_FROM,CORES}`. HOME on disk (tmpfs 16 GB refused).
- `unittest -p 'test_library_*.py'` (`XD_TEST_TMP`).
- Skate ref: scan 2 s, cold 25 min under load, native, return, 0 FATAL.

## Remaining

Trials; Dash 17559 generic (✗ Swap); 13604: generic verdict ✓, generic build not tried; "unregistered function" non-fatal (collect all); `lis/addi` flow; RefPack/zlib; pipeline cache; incremental codegen; Skate as generic; Trials recipes; `--container`; ISO/GOD/STFS e2e unverified; My Xbox/"All Games" tile; AppImage options not replayed on relaunch; Skate: 720p CPU copy, gamma 1.16 approx, MSAA, `.sk1c`.

Old docs: `git show edeedcf:docs/{nxe_jeux,recompilateur_generique,recettes,bibliotheque}.md`.
