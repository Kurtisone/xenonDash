# Games: library, recipes, on-demand recompilation

13604: folder scan → native recompile on 1st launch (cache) → launch (`ngpu_core`) → return. ✗ emulation: D3D functions not recognised → PM4 path (`jeux_fusion.md`), ✗ refusal. 0 game/shader/generated file in repo.

## Flow

AppImage → `~/XenonDash/Games` (`XENONDASH_GAMES_DIR`, `--games-dir`) → `game_library.py init`+`scan` at boot (>4 s in background; auto under AppImage `XENONDASH_AUTOSCAN=1` or `--dash_library_scan`); F6 rescan → My Xbox / Game Library tiles → Play: no cache → detached build (`progress.json`, step n/7), ✗ auto-launch: toast « prêt » (`ready_seq`; build ended while Dashboard closed → toast/box at `ResumeBuild`), game return relaunches `$APPIMAGE`. Refusal (`supported=false`+`reason`) / failure (disk, toolchain): message, imports → `E_FAIL`.

| file | role |
|---|---|
| `common/src/dash_launch.cpp` | registry, `LaunchGame`, `Resolve()`, `XamLoaderGetMediaInfoEx`, `BuildStatePath`/`ResumeBuild` |
| `dash_content.cpp` | aggregate enumerator (512 B) |
| `dash_achievements.cpp` | `AllTitles()` + library games |
| `dash_xam_hud_ui.cpp` | build dialogs (N5) |
| `tools/{xcontainer,game_library,recipe_build,gen_title_xam_imports}.py` (`recipe_build` imports `recipe_util` = files/hashes/progress/log, `recipe_profiles` = D3D profile → headers) | formats, inventory, build, title-mode XAM routing |

Registry: `games.toml` (manual, priority) then `games.auto.toml` (`--dash_library_toml`, `XENONDASH_LIBRARY_TOML`, default `${XDG_DATA_HOME:-~/.local/share}/xenondash/library/`), cache date+size. Never launched: added in memory to `FFFE07D1.gpd` (0 achievements, icon `XamReadTile(Ex)` 1); dates `<profil>/library_played.txt` (HLE profile path only); ✗ GPD write.

## 13604 hub "Play Game"

- `XamLoaderGetMediaInfoEx` (stub → hub gave up; `92236178 922447F8 92244748 923133E0`): out a=media type (1 game disc, 0 none), b=TitleID, c=0; ret 0 (inferred; c=-2 → "no game").
- Play → `XamLoaderLaunchTitleEx(NULL,12)` = "disc" → `Resolve()` → `LaunchGame`.
- Game Library: needs title record created by `CLoaderTask` for `XamContentAggregateCreateEnumerator` items type {4000,5000,7000,80000,D0000}, bits0-1 of +506 zero; reads 512 B (zero-fill). Registry packages: disc game `4000` (`Xbox 360 Game`), XBLA `D0000` (`Arcade Game`, collection `Arcade Games`), icons ✓ both (bench 24/12); `7000` removed Skate icons, cause ?.
- Hub stays black after LaunchTitle → immediate Dashboard relaunch, state `~/.local/share/xenondash/current_build.json` (pid, cache | refusal 1×); `ResumeBuild`.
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
Identity: XEX2 (TitleID, MediaID, version); name/icon XDBF `0x8000` via `runtime dump-xex` (`XD_RUNTIME`) | `xexinfo` (`XD_XEXINFO`) | STFS/GOD header | `Titre <ID>`.

```
xcontainer.py info <p> [--fast] | list <p> [--json] | cat <p> <f> | extract <p> <dst>   # marker .extracted.ok (.extracting = partial)
game_library.py init [--dir] | scan [--dir --out --force --json] | list [--out --json]
```
Scan: → `library/`; depth 8, links followed, hidden ignored; 1 game/TitleID (max version then dir,xex,xdvdfs/god,stfs; rest `alternates`); `not_games` (saves, profiles, themes, updates `B0000`/`default.xexp`, `default.xbe`, module, `FFFExxxx`); `errors`/`unrecognized` non-fatal; cache (path,size,mtime) 144 sources 1.3 s / 0.14 s. A `default.xexp` beside the `default.xex` is applied at build (key = patched image; damaged one = build refused). ✗ update packages `B0000`, further discs of a game: no sample here. Outputs `games.auto.toml`, `library.json` (schema 3: games, dlc, not_games, errors, unrecognized, sources), `icons/<ID>.png` (`icon_oversize` >16 KB), `icons/.cache/`.
```toml
library = true
[game.45410813]
name = "skate."
recipe = "/abs/source"      # dir, default.xex, ISO, STFS, GOD header
type = "game"               # game(4000) | arcade(D0000) | demo(80000) | xna(E0000)
icon = "/abs/icons/45410813.png"   # + format, media_id, version (info)
```
`type`: package type `D0000`/`80000`/`E0000`, else XEX SPA `XTHD`+16 (1 full, 2 demo, 3 download = XBLA, covers an extracted XBLA), else `game`; measured: 3 disc games 1, Trials HD/Fusion 3.
Limits: GOD/CON validated on synthetic only; real: ISO (Kinect Adventures!, bench 30/12: build, launch, activities), LIVE/PIRS (Trials HD: menu); SVOD 2000 unverified; ✗ decryption, multi-disc, `.iso.0`, OG Xbox launch.

## Generic recipe (`games/_generic/`) + `recipe_build.py`

One recipe for every title, ✗ per-game code or recipe (user 25/12; Skate's former recipe: `git show 284759cb:games/…`). `recipe.toml` (schema 1: `[codegen] [runtime] [shaders] mode="scan" [render] mode="native" [build] min_ram_gb,min_disk_gb,arch_flags,estimate_minutes`), `runtime.toml`, `native/{front,null_gpu}.cpp`, `src/` (GenericApp), `games/_generic/tools/scan_shaders.py`; pipeline → `jeux_generique.md`.

`recipe_build.py identify|build|status|launch-info <src>` (build `--force --stages --jobs`); `clean <TitleID> [--all]` (`--all` = + what is left in `sources/`).
Image (ISO/STFS/GOD) → `sources/src-<path hash>`, extracted for the build only: codegen and shader scan want a folder. The built game reads the image:
- `game_data_root` = the image; `runtime/src/filesystem/devices/game_source.cpp` `CreateGameDevice` (folder | XDVDFS | STFS/SVOD) mounts it on `Partition1` (`Runtime::SetupVfs`) and `\Device\CdRom0` (`MountTitleDevices`).
- A package stored on the disc and opened by path (`XContentOpenFile` → `StfsCreateDevice`; Kinect Adventures! `Database.xmplr`) → `HostFileFor`: memfd copy, nothing on disk.
- Success → `drop_extraction`: only `default.xex` stays + `.extracting` (that folder given as a source → back to the image, `xcontainer.pruned_source`). Any rebuild re-extracts.
- `build.ok` `data_root`/`data_sig`: image moved or modified → rebuild; absent (build made before 30/12) → keeps its extraction until rebuilt.
 Variables: `XD_BUILD_TIMEOUT_S` (Dashboard side, 4 h), `XD_NO_HOST_PREBUILT` (common host below), `XD_NO_DISCOVER`, `XD_DISCOVER_KINDS` (`data,code,data-in`).
Stages: identify → prepare → extract → scaffold (`templates/game/`) → codegen → shaders (`shader_cache.cpp`) → compile (`arch_flags` per CPU level `cpu_level`: `x86-64-v3` + FMA if the compiling CPU has it, else v2; `-ffp-contract=off`, else clang fuses `a*b+c`; level checked in `build.ok` → CPU change recompiles; j=min(cores, MemAvailable/1.0 GB = `JOB_GB`; clang peak 0.74 GB measured; `nice -n 15`; recompiled code `-O2 -fno-vectorize -fno-slp-vectorize -fno-unroll-loops` (template, `XD_RECOMP_O3=ON` = old): KA A/B 15/12 (12 threads, no ccache): CPU 2974 → 2600 s (−12.6 %), wall 261 → 230 s; 3 isolated files −10…−26 %; headless run (lavapipe, black both ways) identical to `-O3` build, ? speed unmeasured on Deck. Trials Fusion Deck 15/12 before: 7076 CPU-s, 1905 s wall (3.7 jobs/8 threads) → target ≤ 15 min; ⚠ template change = rebuild (compile only) of games already built)). ✗ `--container`. ✗ launch test after compile (removed 13/12: failed w/o Kinect sensor, user request) → unresolved guest call shows only at play (game log `invalid or unregistered function`; add to `missing_functions.toml`).
Cache `$XDG_DATA_HOME/xenondash/games/<ID>/<clé>/{project,shaders,bin,build.ok,progress.json,*.log,stamps}`; key = SHA-256(XEX image, schema, codegen fingerprint, `[codegen]`+files) (✗ XenosRecomp since 11/12: translator fix = same cache, `Build.ok` + stamp `shaders` → shaders+compile ~2 min, was new key = full codegen ~50 min Deck). Hooks/facade → ✗ re-codegen.
Common host (`tools/templates/host`, `recipe_build.py host_prebuilt`): everything game-independent (ngpu_core, plume, `common/`, XAM HUD, `vk_backend`, `rt_app`, entry point) = 4 static archives, compiled once, not per game. AppImage: `out/host/<key>/` per CPU level (`recipe_build.py host <dir>`); else `<data>/host_prebuilt/<key>/`; else inside the game. Key (`host_key`) = sources, runtime fingerprint, clang version, flags minus toolchain paths, libusb. ⚠ `xd_host`/`xd_xam` linked `WHOLE_ARCHIVE` (unreferenced `RT_HOOK`). Measured 31/12 without ccache, Trials HD: host 381 CPU s once, game with host ready 69 s wall, 711 CPU s (host included: 114 s, 1092). Fresh AppImage build of Trials HD uses the shipped host ✓ (84 s). `--check` (`make_appimage.sh`) = same key from the embedded tools, else build fails.
Shared base (`tools/game_store.py`): `bin/` libs + XenosRecomp + `shader_common.h` = hard links into `<data>/common/<hash>-<name>` (identical in every game of one AppImage; measured 156 MB per 2nd game); linked after `portable_bin` (⚠ never patch a `bin/` file in place afterwards); entries with 1 link pruned after a successful build and `clean`; ✗ hard links → copy stays. `project/{generated,out}` kept (user, 26/12: rebuild stays incremental).
ccache for game builds (`recipe_util.{ccache_setup,write_pch_sums,stable_root}`; in the AppImage toolchain): `<data>/ccache`, 2 GB; objects reused when only the cache key, AppImage version or mount point changes. Needs all of:
- `CCACHE_BASEDIR` = `games/<ID>/<key>`, `NOHASHDIR`, `COMPILERCHECK=string:<clang --version l.1>`.
- PCH = only the `#include <…>` of `xdgame_pch.h` (template): a PCH holding an absolute cache path never hits.
- clang PCH = not byte-reproducible → `<pch>.sum` (hash of the preprocessed header) + `CCACHE_PCH_EXTSUM`; PCH itself built with `CCACHE_DISABLE`.
- AppImage: build through `<data>/build-root` (no version) with `-no-canonical-prefixes` (else clang → mount path); toolchain wrappers ✗ `readlink -f`.
- `--gcc-install-dir=<sysroot>/usr/lib/gcc/…`: found via `lib -> usr/lib`, C++ header paths hold `..` that ninja collapses lexically → missing deps, every rebuild = full.
Measured 27/12 (same PC, Trials Fusion): new cache dir 284/290 hits, compile 24.6 s; AppImage layout, version + mount point changed: 286/291, 16.9 s. ✗ measured on Deck.
Disk per game ≈ 0.75 GB+: `project/{generated,out}` 0.5-0.7 GB, kept by decision.
Build speed 23/12 (same PC, no ccache, KA 12 097 shaders): cold build 303 s = scaffold 11 + codegen 33 + shaders 105 (from the start of codegen) + compile 186. Before: compile 271 s vs 181 s alone, same conditions, 12 jobs (clang instructions 5417 → 4243 G, −22 %); shaders ~206 s, after codegen; codegen +26 s per pass; whole before `?` ≈ 9 min (sum of stages, not run).
- Shaders: translated during codegen (`recipe_util.Ahead`: scan + XenosRecomp started once the image is extracted, joined in `do_shaders`); `shader_cache.cpp` `#embed`s its byte tables (`ngpu_core/translator/ORIGIN.md` 0025; text = 75 s in one clang). DXC cost = full spirv-opt, then clang front end; ✗ `-O0` (−35 % CPU, SPIR-V +33 % → work moved to the driver in game), `-Vd` (−7 %, loses the check that rejects a broken shader), dedupe (5 % identical outputs), malloc tunables (slower).
- Codegen: pointer tail (`find_ptr_funcs.py` from the `lis` able to form a code address, `filter_inside.py` extents only before a candidate) 28 → 2 s per pass, output byte-identical (KA, Crackdown, Trials). Not run twice: `-DRUNTIME_CODEGEN_IN_BUILD=OFF` (`do_compile`; else ninja, no record of the command in a fresh tree, repeats a whole pass, 21 s KA, before compiling). Every branch emitted as a call declares its target (`emitCtx.reference`): no more « use of undeclared identifier `sub_…` » → repair pass (+1 codegen, reconfigure, 12 files).
- Recompiled code: `cr`, `xer`, `ctr`, reservation as C++ locals when `register_liveness.cpp` proves no function reads them across a call (`LOCAL_REGISTERS` in `recipe_build.py`; refused per game: KA + Trials keep `ctr`, Skate keeps `cr0`; ✗ `non_argument`/`non_volatile_as_local`: real cross-function uses); code model `small` (`RUNTIME_CODE_MODEL`); `ppc_trap` out of line. clang instructions KA −15.5 %, Skate −10 %; machine code −24 % / −21 %. ? in-game speed.
- Another output language: front end = 27 % of clang time, LLVM optimisation 38 %, machine code 35 % → LLVM IR or Rust instead of C++ would save at most the 27 %. PCH 3 %. PGO clang −8 % for 282 MB: ✗.
- Deck, KA 06/12 (older build): codegen 1136 + shaders 178 + compile 3643 s. ✗ Deck not remeasured.
Times (Ryzen 5 5500U ≈ Deck class; KA 12/26): first build 1200 s = codegen 620 (3 passes ≈ 200 s, single thread, load 1.3/12) + shaders 85 + compile 455; rebuild w/ new shaders 99 s; Skate 940 s. Codegen continuations (14/12): closed in one pass by branch scan (`close_continuations`: b/bc LK=0 leaving a block, not a function start) → KA 3 → 2 passes (145 s for identify→codegen before, 42 s/pass). The former « false positives » were unresolved **conditional** branches: logged with a prefix, never collected, left as `RT_FATAL` in the built game (KA: 4 sites → 0). Trials `?` 5 → 2 passes (not remeasured).
Codegen pass Trials (55 523 fn): 134 s → 40 s, output byte-identical (461 files unchanged): `phases::Register` called `addFunction` ~55 000× with per-add `notifyFunctionAdded` (scan of the whole graph, quadratic, 95 s) → `begin/flushDeferredAddNotifications` around Register (as GapFill). Remaining per pass: Discover 29 s, Write 10 s, rest <1 s. Changes `runtime_codegen` fingerprint → every game cache codegen'd once more.
Measured 13/12 (Ryzen 5 5500U, 12 threads, Trials, sampled every 5 s): total 612 s = scaffold 10 + codegen 290 (1.0 core; 5 passes × 41 s, continuations 17 → 2 → 1 → 1 → 0 = 47 % of total; ⚠ pre-`close_continuations`: 14/12 = 2 passes, 23 continuations → 0, KA (66 083 fn) 134.6 s = init 7 + 2 × (runtime 42-43 [Discover 27 + Write 14] + Python tail `find_ptr_funcs` 10 + `filter_inside` 11); tail added 0 functions in 4/4 games; 15/12: `discoverPendingFunctions` batches `addFunction` notifications (`notifyFunctionAdded` walked 65 k nodes per add = 58 % of a pass) + default = Python tail every pass: KA 135.1 → 86.7 s, Trials Fusion 120.5 → 69.7 s (58 709 fn), Crackdown 68.3 → 48.8 s (2 passes each), `generated/` byte-identical (only `codegen.d` paths differ); `XD_CODEGEN_PTR_LAST=1` = tail on last pass only: KA 63.9 s byte-identical, ⚠ Crackdown 58.7 s but 3 passes (1 tail candidate found a pass later) and 17 functions in other files; Skate ✗ (no `image/`); ✓ 18/12: parallel `emitCpp` (`codegen_writer.cpp`, CVAR `codegen_threads` / `RT_CODEGEN_THREADS`, 0 = min(cores, 8), 1 = serial; atomic index chunks of 16, slots `bodies/sizes/references[i]`, one `referenced` set per function, `mm_macro` local, `RTCODEGEN_*` messages held per function by `LogCapture` (`codegen_logging.h`) and replayed in function order → `codegen*.log` identical to serial): runtime pass KA 16 → 7-14 s (variable), whole KA 86.7 → 65.6-72.1 s (serial same binary 82.7), Trials Fusion 69.7 → 57.9, Crackdown 48.8 → 39.0; `generated/` + `sources.cmake` + `codegen.partition.json` + `functions.generated.toml` byte-identical on 3 games, 4 KA runs (1 serial, 3 parallel) identical, ThreadSanitizer (6 threads, KA) 0 report; ✗ in-runtime continuation fixpoint (18/12 measurement): warm pass 2 = 7.0/5.8/4.0 s (KA/Trials Fusion/Crackdown), ceiling < 10 s, `knownFunctions` snapshot per iteration (`phase_discover.cpp` `discoverPendingFunctions`) + `OutputPartition::Assign` from previous `partition.json` → byte identity not guaranteed; only lever > 10 s = skipping tail 1 (`XD_CODEGEN_PTR_LAST`), non-identical on Crackdown; not coded; `-O1` on recompiled code: CPU −11.8 % (KA, 8 files A/B, PCH rebuilt at -O1), .o +5-11 %, instr +9 %, speed unmeasured) + shaders 10 (1 core) + compile 260 (10.4 cores) + 40 s of the former launch test. clang peak 0.74 GB/job, 12 jobs 4.97 GB (KA/Crackdown unmeasured). Rebuild w/ missed shaders 58 s. Runtime+Dashboard: 424 s, 11.2 cores. Deck: Trials 1140 s, Crackdown ~2600 s; 3 jobs/8 threads with the former 2.2 GB divisor.
Purge (`purge_old_caches`, under `build.lock`, at build start and success): keeps `XD_KEEP_CACHES` (1 = current only; +1 at build start while the current key has no `build.ok`: the playable previous build survives a failed rebuild) keys incl. current + newest unfinished key (no `build.ok`; none after a successful build); before 11/12 unfinished keys never purged (KA Deck: 8 × 0.8 GB). Game logs `bin/logs/<exe>_NNN.log`: `prune_game_logs` at `launch-info`, 3 runs ≤ `XD_GAME_LOG_MB` (256), newest truncated (head kept). ✓ 22/12 `InvalidFunctionTrap` (`runtime/src/system/function_dispatcher.cpp`; was KA 574 MB/run): each (target, caller) logged once with backtrace, then counted (`[trap]` every 10 000).
Compaction (`tools/project_store.py`): after a full successful build (and on `build` of an up-to-date cache) `project/` → `project.tar.gz` (gzip 1, executable + `.so` at `out/build/` root left out: duplicates of `bin/`), folder removed; restored before the next build with mtimes to the ns (ninja relinks only). Rule: `project/` present wins over the archive (renames only → never half-removed; also covers a rebuild by a version without compaction); unreadable archive dropped. `cibles.py`/`desasm --cpp`: packed code extracted to `out/jeux/.genere/`. Measured 30/12: Kinect Adventures! 715 → 150 MiB (pack 6 s, unpack 4 s), Trials Fusion 475 → 99. `host_prebuilt/`: last requested key only (`purge_prebuilt`).
`launch-info` never extracts (reads `default.xex` of an image / GOD / XBLA alone; whole extraction = build step, `.extracting` → `.extracted.ok`, resumed after a kill). Generic, not built: ✗ refusal from the cached `d3d_match` report (unsupported D3D → PM4 build).
Skate ref: image `5b7c7cf4a9c2dafe55b13aaa1d91b5930aafbb94b5effc852ed8ac3f84196fb9` (0.0.0.3, `21D6D331`); numbers → `jeux_generique.md`.
Lost with Skate's recipe (25/12): video settings in its pause menu, « quitter » entry in its main menu (generic quit dialog kept), EA intro skip, `scene_msaa_off` option, CPU perf log, widescreen widening.

Null GPU: publishes `*(dev+10896)`=`dev+10908` + 60 Hz vblank.

| | 6770 | Skate (XDK 5632) |
|---|---|---|
| WaitFence | `9212A418` | `82CB11C0` |
| WaitDrain (+60) | `92129788` | `82CB0060` |
| WaitSecond (+4) | `921296F0` | `82CAFF88` |
| Vblank | `92121210` | `82CCB758` |

Same `+10896/+10908`; beyond ≠ (14884/14876) → per-game table.

## Pipeline

→ `jeux_generique.md` (d3d_match, facade, codegen, shaders, title mode) ; Kinect Adventures! → `jeux_ka.md` ; Fusion/Trials → `jeux_fusion.md`.

## Game options (25/12, `common/src/dash_game_options.cpp`)

- Settings `${XDG_CONFIG_HOME:-~/.config}/xenondash/jeux.conf` (`key=value`): `limite`, `limite.<TID>` (30/60/0 = none; absent = general, general absent = automatic, `ngpu_core.md` « Frame cap »), `garde.<TID>` = declined update revision. `LaunchGame` exports `DASH_NGPU_FPS` to the game (not if already set).
- Menu = X held on any pad at launch (games built here, Game Library or hub): Xbox box `Jouer` / `Ce jeu : …` / `Tous les jeux : …` (A on the last two cycles and reopens; B = back).
- Game page (`Arcade::CTitleActionPanel`, `TitleActionsPanel.xur`: `Play Game` / `Delete Game`): console legend X `Options` = same menu, same games (recipe), B = back to the page (`dashboards/2.0.13604.0/src/dash_game_legend.cpp`). Reuses the scene's `legend_x` (+3220), `Rate` = LIVE rating, never offline (flag +3296; left alone when set). Hooks: `sub_9229B728` (list + legend refresh: text `sub_92266D08`, then SetEnable `sub_922DC328` + SetShow `sub_9216E3F0`; both needed), `sub_9229C030` (control pressed). Game = title record +3256, +40 list of installed copies, file name copy+264 `xdlib_<TID>`. So X then A with X still held: menu on X alone (`ShowMenu`: 1 request per 1.5 s).
- Update: `launch-info` adds `previous_cwd`, `update_rev`, `changes_fr`/`changes_en`, `previous_limit` when the newest runnable build (same XEX; `bin/` self-contained: own `libruntime.so` + XAM libs) comes from other tools (key, `recipe_rev`, runtime or XenosRecomp). Box « recompilation recommandée » + changes: `Recompiler maintenant` / `Jouer sans recompiler` (remembered until the next revision; asked again from the menu) / B = nothing. Legend X `Options` (`xam_services.md`): options box, decline not remembered, `Jouer` = previous build, B = back to the update box; X held at launch counts only once released. Current-version build behind on missed shaders/functions → rebuilt without asking (unchanged). No XAM HUD → rebuild (unchanged).
- Changes list: `games/changements.json` (`n` increasing, `fr`, `en`; newest 4 since the `change` recorded in `build.ok`, none = all). Add an entry when an update matters to the player; `CHANGES_LIMIT` = first `n` whose builds know the cap.
- Hub launch (`tl_hub_call`): a box needs a relaunched Dashboard (hub otherwise stays black): env `DASH_GAME_MENU=<TID>[:options]`, read by `dash::launch::Init` (also the way to open the boxes on bench).
- ⚠ A box asked from another box's answer (`Ask` in `then`): XAM refuses it (r3 = 5) while the first closes → hudui retries for 5 s.
- Bench 25/12 (Skate): update box → decline → options → 30 → `jeux.conf`, old build relaunched with `DASH_NGPU_FPS=30`; rebuild from the box; X held (`xdotool keydown x`) from Game Library detected; game measured 60.0 / 30.0 images/s. Deck ✗.

## Licence

`XamContentGetLicenseMask` (`dash_library.cpp`, strong hook, bypasses hosted XAM) = 1 (full game) for every title (user decision 13/12: extracted folders carry no licence header); `RT_LICENSE_MASK=0` → trial. ✗ verified in a game. `recipe_rev` covers `common/` (hook change → cached games relink, no codegen).

## DLC

- Marketplace package (STFS, content type 2) anywhere under the games folder (not inside a game folder, ✗ zip/rar) → scan `--content <XAM data root>/Content` (Dashboard passes it) copies it to `0000000000000000/<TID>/00000002/<file name, else ContentID + TID[:2]>` → XAM enumerates and mounts it read-only for the title. No recipe or rebuild involved.
- `<data>/dlc.json` = copies made: deleted from Dashboard Storage → not copied again while the source stays; source removed, then a scan → forgotten (re-adding reinstalls). Games folder absent → nothing installed nor forgotten.
- Verified 29/12 (bench, Trials HD 0.0.1.2, Big Pack + Big Thrills): tracks marked « + » at the end of the difficulty lists, `Ode to Joy` (Beginner) plays; no title update needed. Deck ✗.

## AppImage / e2e

⚠ AppImage mount path changes per launch: game CMake cache keeps stale `pkg-config` → relink fails `PkgConfig::LIBUSB … not found` → `recipe_build.py` purges `PKG_CONFIG_EXECUTABLE/__pkg_config*/LIBUSB*/pkgcfg_lib_*` (`-U`) each configure (✓ reproduced, Deck ?).

AppImage 49.9 MB as measured before toolchain (19.8 `--no-build-tools`); current → `technique.md`. `usr/share/xenondash/`: `tools/*.py d3d_signatures templates xexinfo games/ ngpu_core native_gpu common cmake`, `out/runtime/stage`, XenosRecomp (+`shader_common.h` else SIGSEGV), `libdxcompiler/libdxil`; `TOOLS_DIRS/ROOT_DIRS`. AppRun: link `~/.local/share/xenondash/runtime-<v>` = `XENONDASH_ROOT` (stable paths), `XD_XENOSRECOMP`. Host outside embedded toolchain: python ≥3.11, clang, cmake, ninja, 4 GB free.
- `dashboards/2.0.13604.0/e2e_jeux.sh`: Xvfb :94, temp HOME, `taskset` 6; `E2E_{GAME (requis),OUT,HOME,DISPLAY,CACHE_FROM,CORES}`. HOME on disk (tmpfs 16 GB refused). Reads `logs/{xenondash-,.runtime-}*.log` since 29/12, ✗ rerun since (needs an AppImage).
- Without AppImage (✓ 29/12, Crackdown: Dashboard → game with XAM → killed → Dashboard back → game again): `python3 tools/radv.py sess start <n> --data <d> --env XDG_DATA_HOME=$PWD/out/jeux` + the cvars `dash_launch` (title ID) and `dash_launch_delay` (12) as `--env RT_<CVAR>=…` (inherited: the returned Dashboard launches again).
- `unittest -p 'test_library_*.py'` (`XD_TEST_TMP`).
- ✗ Skate end-to-end from the Dashboard not remeasured since it became generic (25/12).

## Remaining

Trials; Dash 17559 generic (✗ Swap); 13604: generic verdict ✓, generic build not tried; `lis/addi` flow; RefPack/zlib; pipeline cache; incremental codegen; `--container`; GOD e2e unverified; My Xbox/"All Games" tile; AppImage options not replayed on relaunch; Skate: minimap disc patches, fresh-install missing shaders.

Old docs: `git show 9aed018:docs/{nxe_jeux,recompilateur_generique,recettes,bibliotheque}.md`.

## Open: Deck recompilation

Kinect Adventures! playable on bench (`jeux_ka.md`); Deck 6/12 recompilation every launch: cache `683169d9` built 14:09 (5008 s), play adds missed shaders (3244 → 3252) → `Build.ok()` rebuild (normal) → XenosRecomp -7 (SIGBUS) ~59 % (1st DXC error; same input OK on PC) → failed, retried each launch; ? AppImage mount gone (Dashboard relaunched/closed during build), fix AppRun `wait_builds` 10/12 (`technique.md`), ✓ Deck 26/12 (KA 2nd launch, user); generic to improve: notifications, final render; Trials Fusion → `jeux_fusion.md`; verify on Deck one-pass continuations + in-game function harvest (14/12, `jeux.md`); Crackdown (dedicated recipe); real ISO/GOD.

`dash_shaders.batch`: resumes and memoizes every result, failures included (`<out>.travail-out/memo.jsonl`: sha1 of container + XenosRecomp binary + `shader_common.h` + mode) → a SIGBUS shader is not retried every launch; tests `test_shaders_reprise.py`.
