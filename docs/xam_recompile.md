# XAM, HUD, XUI 13604 recompiled (`dashboards/2.0.13604.0`)

Loaded in Dashboard process, native rendering. Bench measurements Nov 2026.

## Paliers (markers cited by code)

palier A XAM decoded + codegen · palier B black hub = function tables overlapping dash · palier C `function_table_base` · palier D hub with XAM · palier E import redirection · palier F `XamShowMessageBoxUI` accepted · palier G recompiled HUD + module imports · palier H virtual pad `XInputd*` · palier N2 native HUD rendering · palier N3 vk/createprofile, heaps 8/9 split, `regen_xam_modules.py` · palier N4 profile via XAM + STFS · palier N5 HUD boxes from host.

## Modules (`dash_manifest.toml` `[[modules]]`, 27)

| module | guest path | base | table | role |
|---|---|---|---|---|
| xam | `game:\xam.xex` | `817E0000` (+570000) | `84000000` | system apps, profiles, UI, session |
| hud | `game:\flash\hud.xex` | `913E0000` | `84800000` | boxes, Guide (1133 fn) |
| vk | `…\flash\vk.xex` | `917D0000` | `84900000` | virtual keyboard |
| signin | `…\flash\signin.xex` | `90100000` | `84A00000` | sign-in / No Profiles |
| createprofile | `…\flash\` | `90100000` | `84B00000` | profile name |
| gamerprofile | `…\flash\` | `90100000` | `84C00000` | gamer card |
| deviceselector | `…\flash\` | `916D0000` | `84D00000` | untried |
| ximecore | `…\flash\` | `91680000` | `84E00000` | IME, untried |
| Guide_AvatarMiniCreator | `\sep\20352400\Guide.AvatarMiniCreator.xex` | `90100000` | `84F00000` | avatar choice |
| dashnui | `\Device\Harddisk0\SystemExtPartition\20352400\dashnui.xex` | `9E490000` | `85000000` | NUI (`kinect_hle.md`) |
| dash_nuihub | `…\20352400\dash.nuihub.xex` | `9CE80000` | `85400000` | Kinect Hub |
| nuihud | `\sep\20352400\nuihud.xex` | `90100000` | `85500000` | NUI HUD |
| Guide_NuiTroubleshooter | `\sep\20352400\Guide.NuiTroubleshooter.xex` | `90100000` | `85600000` | |

`huduiskin.xex` = resources (`XamStrings.xus`), no code. `AvatarEditor.xex` = separate exe (`dashboards/2.0.13604.0/avatar`).
- +4 (base / table): `Dash.NuiTroubleshooter.lex` 9CB50000 / 85700000, `dash.NuiFirstUse.xex` 9D950000 / 85800000, `dash.natalpregame.xex` 9C7D0000 / 85C00000, `dash.firstuse.xex` 9B760000 / 85E00000 (`XdfLoadXexFromCache`, `kinect_ui.md`).
- +10 (14/12, table bases): `Dash.FieldCalibration.lex` 86200000, `Dash.Kiosk.lex` 86400000, `Dash.AttractionScreen.xex` 86500000, `dash.ExtraAVCodecs.xex` 86600000, `Dash.MP.Offline.lex` 86A00000, `livepack.xex` 86C00000, `Xam.Community.xex` 87600000, `Xam.LiveMessenger.xex` 87700000, `Xam.WordRegister.xex` 87800000, `natalsu.xex` 87900000; XEX copied into `assets/sep/` from the update. FieldCalibration loads, then needs `XeKeysGetKey` (console key, stub → box `80004005`). `BiometricSetup.xex` (base 92000000) = separate exe → « Kinect ID ».

## Bases and tables

- XEX not relocatable. Shared base `90100000` → only 1 loaded at a time (like console).
- `function_table_base` (`[[modules]]` key added to codegen; default end of image): without it, XAM table at `81D50000` = `82000000-82477098` → overwrote dash.xex (FATAL import `92000D64`). Tables w/o PHYSICAL overlap (dash `82000000-82EA8000`, XAM `817E0000-81D50000`, HUD `813E0000-8142C000`).
- Heaps `0x8`/`0x9` split (`RT_ALIAS_XEX_HEAPS=1` = alias); else vk overlapped XAM (null jump tables, SIGILL "switch case out of range").
- `UnloadUserModule`: `recompiled_module_keys_` → XUI reload OK.

## Regeneration

- `python3 tools/regen_xam_modules.py` after any manifest/overrides change, then build. One codegen pass for all XEX, same base or not (22/12: each image copied, module unloaded before the next; `--target` groups dropped, each regenerated `dash.xex` too). ABSOLUTE manifest path (else fingerprint ≠ → CMake regenerates all). Then `xam_unimpl_patch.py` (replaces leftover `RT_UNIMPLEMENTED`; now 0: codegen emits crmove, crnot, vavguw itself), `gen_module_xam_imports.py` (→ `generated/imports/`, ignored, compiled into each module by CMake glob), NUI: `gen_nui_dash_imports.py`.
- ⚠ standalone `runtime codegen --target` overwrites `dll_targets.cmake` and `module_registry.cpp`: go through script.
- Overrides `overrides/<m>_auto_overrides.toml` (written), manual only `xam_overrides.toml` (new `<m>_overrides.toml` → add to manifest `includes`) via `tools/codegen_module.py`; XAM 16914 fn, 9 unresolved, 83 via pointer.
- CMake adds `generated/<d>/dash_register.cpp`; `ENABLE_EXPORTS ON` on `dash` (`xam_skip_device_auth`, `hudd3d_call`, `CallModuleImport`).
- `xam.xex` (XEX1 key): `tools/xex_rekey.py` (AES `cryptography`|libcrypto|python; `XEX_REKEY_AES=`) → retail; `assets/flash/xam.xex` AND root (`assets/xam.xex`); load code 2 = block hash (wrong key). Source `xeBuild-Data-13604.zip`. Version: `xexinfo` (`xboxkrnl v2.0.13604`).

## Loading (`dash_app_base.cpp`, `dash_xam_runtime.{h,cpp}`, `dash_xam_host.cpp`)

- `main.cpp` default `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`. Flash mounted before XAM; `Partition1 MU0 \Device\CdRom0`(empty) on `DASH_XAM_STATE` (`${XDG_DATA_HOME:-~/.local/share}/xenondash/xam`); `game:`=flash.
- Loaded on async system thread (`RunInSystemProcess`; `DASH_XAM_SYNC=1`). `KeGetCurrentProcessType`=2 if lr in XAM/HUD (`InXamImage`, `90000000-91800000`).
- Hook `XexLoadImage`: bare name → `game:\flash\<n>`; any recompiled module of the extended partition recognized under `\sep` and SystemExtPartition (`RecompiledSystemExtPath`), non-recompiled one refused (`0xC0000034`). `dash.xex` side: `XdfLoadXexFromCache` → `g_cache_modules` (12 names).
- Resources: `XexModule::is_resource_module()`, `XexGetModuleSection`.
- XUI on demand: `8189BE20` (app 254) copies name to `81BFCAE8+224`, `81894210` `XexLoadImage(n,40000008)`, `818943E8` unloads; end `XamAppUnloadSelf`.
- `[[midasm_hook]]`: `818CD070` (`\Device\DeviceAuth` else `KeBugCheck(29)`) neutralized (`src/xam_neutralize.cpp`). XAM apps: table `817E4B60` (FC xlivebase FD uvbase FB xgi FA musicplayer F7 LiveMessenger F5 ximecore F4 Community F2/F3 avatar F8 cert), `818951C8`.
- `KeBugCheck(Ex)` logs then fatal (`14c5f205`).
- Title start waits for XAM's title init (`dash::xamhost::WaitTitleInit`, 30 s max): loader `8187A310` → `XexStartExecutable(81879B48 → 818798E8)` creates the title XAM heap (index 0, `[81C061AC]`); console ? runs it on the title main thread before the entry point, here a system thread. Without the wait, a replayed sign-in (language restart, return from a game) + slow loader: on-behalf-of-title XAM task → `XamAllocEx` (`818BA678`) `RtlEnterCriticalSection(0)`, SIGSEGV address `0x18` (Deck 23-24/12). Slow loader = USB scan: `818786C8` → `ObReferenceObjectByName` blocked while `HostPathDevice::Initialize` walked the whole SD card; now walked on a host thread, outside the lock, then signalled like a hotplug. Repro: `DASH_MASS_DIR=/usr` + `session.txt` `xuid0=` (before 5/5 crash, after 0/5). ✗ games: `xam_title_host.cpp` does not wait (same chain; race ? unmeasured).

## Dashboard import redirection (`common/src/dash_xam_redirect.{h,cpp}`)

→ `xam_redirection.md` (same section title).

## Avatar editor

- `AvatarEditorOption2`: `XamLaunchAvatarEditor` (ord 2011) → exe `avatar` (base 92000000 = dash → separate process, supervisor `LaunchGame`).
- Dashboard writes `<DASH_XAM_STATE>/session.txt` (`dash_session.cpp`: 4 XUID, launch data `EPIX` 0x10C B: +4 user, +8 r4, +12 wstr); editor reads before title (`OnPostSetup`), replays `XamUserLogon(XUID[4],424)` once `XamProfileFindAccount(XUID)` = 0 (max 12 s; ⚠ XAM bound ≠ profiles enumerated: `0x57` → logon `8007065B`, title without account, editor « The player signed out », 22-23/12). Save: `XamAvatarSetManifest` (GPD `63E80044`) → `XamLoaderSetLaunchData`+`LaunchTitleEx(NULL)` → `session.txt` (+1020 B return), quits, Dashboard relaunched and reconnects. No B at main menu. Any Dashboard restart (language ✓ bench, game build ✗ measured) hands accounts over the same way (`HandOverSignIn`, `dash_launch.cpp`).
- Exe: `DASH_AVATAR_EXE` | neighbor `avatar` | build `-avatar`. Absent → logged fallback option 2 `XamShowAvatarMiniCreatorUI(user,2)` (ord 1700, deferred: sync after `XamAppUnloadStack` → 5). signin (no avatar), createprofile, MiniCreator: signin/createprofile keep option 2; MiniCreator Y (« Customize ») → editor (✓ bench AppImage). Since version 13604 is announced, `dash.xex` may launch it by `XdfLaunchNewImageFromCache(AvatarEditor.xex, EPIX 0x10C)` (Deck log 13/12: refused) → same editor launch (✓ bench 23/12, Hub tile command, avatar shown). MiniCreator w/o B (A/Y). Dev build `avatar` has no XAM modules beside it (endless spinner) → test the AppImage, or `DASH_AVATAR_EXE` = folder with `avatar` + the Dashboard build's `lib*.so`.
- ✓ 2/01/27 Guide > Profile > Edit Profile > Avatar (`gamerprofile` `sub_90109770`, caller = XAM UI thread, system process): in-process swap must not run on it (`Exit(0)` killed XAM's UI thread: white panel, no B; dash main thread, no wait in its render loop, survived `TerminateTitleThreads` → SIGSEGV under gdb). `SwitchTo` from a system thread only records it; title main thread runs it at `XamIsUIActive`, XAM UI closed (`gamerprofile` closes it itself; else `XamAppUnloadStack(1)`). Editor is a title: no B back to Edit Profile, exit = Save and Exit. ✓ bench. ✓ bench editor Guide > « Xbox Dashboard »: for XAM the current title stays the Dashboard, `XamLoaderRebootToDash` (ord 2105) only posts a navigation → `CallModuleImport` swaps back to the Dashboard.
- AppImage: `usr/bin/avatar` (⚠ absent → `make_appimage.sh` fails, `NO_AVATAR=1` to override; 6/12 AppImage built without → Customize Avatar = MiniCreator; `tools/xd build` builds it, `assets/AvatarEditor.xex` linked from `~/.local/share/xenondash/<version>/SystemExtPartition/20352400/`), relaunch `XENONDASH_EXE=avatar`, log `avatar.log`; shaders `shaders/avatar` (89/91 measured, 91/91 with patch 0010).
- Return to My Xbox: command 35 (`dash_return_channel.cpp`, `DASH_RETURN_CHANNEL=0` → Welcome); grey silhouette: `git show a3b684cf:docs/historique/xam_recompile.md`.
- ✓ bench 25/12 (RADV, pad, vs oracle): main menu, features, style, item grids, colour palette, body size (change kept), LT rotation, outfit save (keyboard, thumbnail), Choose New Avatar (→ editor menu, pick kept after Save and Exit), Save and Exit → Dashboard shows the change, reopen (✗ open: Dashboard reopens on Welcome, not My Xbox; launch data command 0, also Deck logs `775c6ff4`; ? editor `XamLoaderSetLaunchData` reaches XAM, not `session.txt`). Marketplace, Gamer Picture = « only available with an Xbox LIVE profile » ; no props owned; Deck ✗.
- ✓ 25/12 outfits gone at next launch (Deck): editor `xam.xex` imports w/o `common/` hook stayed HLE (only dash had the weak routing) → write `XamContentCreateEx` → runtime HLE `~/.local/share/avatar/<virtual XUID>/584D07D1/00000001/OUTFIT00_*`, enumeration (`XamContentCreateEnumerator`) → XAM partition; `XamUserWriteProfileSettings` likewise (« Introducing Outfits » every launch). Fix: `avatar/CMakeLists.txt` generates the same weak routing (`avatar/xam_hle.txt`, empty; mechanism `xam_redirection.md`). ✓ bench: 2 saves, delete, relaunch after each, wear saved outfit; files `Content/<XUID>/584D07D1/00000001/`; intro flag written at Save and Exit. Outfits saved by older builds stay in the HLE folder (✗ migrated). ✓ 25/12 editor in process too (`--aussi`, `xam_redirection.md`). ✗ Deck.
- ✓ 14/12: garbled tile labels after an icon grid = stale resolve; ✓ 25/12: dimmed tiles and side preview columns invisible = window coordinates ignored (both `ngpu_core.md`).
- ⚠ Bench by pad: intro panels (« Introducing Props/Outfits/Awards ») take A only; B from the name keyboard returns to My Outfits (not My Style); « Remove … » returns to the parent menu by itself.
- Codegen (`avatar_overrides.toml`: committed, ✗ regenerated by the build, despite its header): a data word in a C++ EH IP→state table (FuncInfo `1993052x`) is not a function pointer. 50 such entries split `.pdata` functions (920E7E50 at 920E7EF0 → 4 `RT_FATAL` back to 920E7EC0, state 508=2): removed; `codegen_loop.without_eh_state_maps` prevents them. `biometric_overrides.toml` keeps 5 (✗ cleaned, 0 `RT_FATAL` from them).
- `RT_FATAL` 92231AE8/EC → 92231D1C (statically linked NUI, `PsCamDeviceRequest` code 0, states 6/7 → word 0 past the function): unreachable, hook gives 2/4/8 or error; guest would fault too. Same code in `biometric` (921968B0 → 92196AE4). ? `avatar` registers no `kNuiRanges` for its own copy → `NuiClient` false → state 8 = « not ready » (read in code, ✗ measured running).

## Kinect ID

- `dashboards/2.0.13604.0/biometric` (base 92000000, separate process like the avatar editor): Hub tile → `XdfLaunchNewImageFromCache(BiometricSetup.xex)` → `LaunchBiometricSetup` (`dash_launch.cpp`), exe `DASH_BIOMETRIC_EXE` | neighbor `biometric`; title exit → Dashboard relaunched. ✗ not in the title swap.
- Entry held until the XAM sensor state machine is ready (~6 s); its NUI library talks to XAM app `0xFE` (`XMsgInProcessCall`) → recompiled XAM (`RouteNuiMessagesToXam`).
- Rendering, shaders → `ngpu_core.md` (per-title profiles, VS linking, `ngpu_from`).
- ✓ bench 23/12 (`rec6`, lavapipe): tile → pages 1-3 → « Continue as » → pose game (avatar + silhouette) → B → Dashboard; « Choose a Profile » / « Choose Another Profile » → `XamShowNuiSigninUI(tracking, FF, 1000001)` → profile list → logon → pose game. Suites `menus` 10/10, `squelette` 1/1.
- ⚠ Pad focus stays on the hidden « Next » of page 1 after a page change (XUI linked in the title, no host code; press handler `sub_920D5A48`, control in r4): A repeats page 2 until the hand has hovered a button. Bench: repeat keys, or gdb: r4 ← page control (`+0xCC` page 2, `+0xDC`/`+0xE0` profile buttons) at `sub_920D5A48`.
- ✗ Real sensor: enrolment, recognition, buttons pressed by hand.

## Title swap, XAM resident (default since 25/12; `DASH_TITLE_SWAP=0` = off)

→ `xam_swap_reseau.md` (same section title).

## Network (virtual NIC)

→ `xam_swap_reseau.md` (same section title).

## HUD, input, profile, partition, Guide, Media

→ `xam_services.md` (palier N2 HUD rendering, palier H input, palier N4 profile/storage, extended system partition, Guide, Media).

## Variables

| var | effect |
|---|---|
| `DASH_XAM_MODULE` | 2 module+entry, 1 module |
| `DASH_PROFILE_MODE` | `xam`; ⚠ useless without MODULE ("OK" capture = HLE) |
| `DASH_XAM_STATE`, `DASH_XAM_REDIRECT` | |
| `DASH_XAM_SYNC`, `DASH_XAM_FIBER_FIX=0`, `DASH_XAM_INPUT_PATCH=0`, `DASH_XAM_GFXNOTIFY=0` | diagnostic (old behavior) |
| `DASH_VIDEO_DISCOVERY=0` | |
| `DASH_VIDEO_MODES=WxH,…`, `DASH_VIDEO_START=WxH`, `DASH_VIDEO_LINK=1\|2\|3`, `DASH_AVPACK=n`, `DASH_VIDEO_FLAGS=n` | display: host modes forced (default `/sys/class/drm/*/modes` of connected outputs), mode announced at boot (⚠ 4:3 start = grey screen if announced non-wide), link type (1 = VGA fixed PC list), AV pack (6 VGA, 8 digital, 4 digital+A), display flags (default 0x100 = HDMI, 0 = DVI) |
| `DASH_XEKEYS_STATUS=hex` | default 4 |
| `DASH_XAM_TITLE_WAIT_MS=ms` | title mode: how long a title's call waits for XAM to be bound (60000) |
| `DASH_MEDIA_NOTIFY=id:param`, `DASH_TRACE_MEDIA=1` | media notification test; every `XamLoaderGetMediaInfo` call logged |
| `DASH_XAM_TRACE_MODULE=n`, `DASH_XAM_EXPORTS=ords`, `DASH_XAM_ALT=nom` | `[xamtrace]`; addresses; other module |
| `DASH_HUD_SHADERS`, `DASH_NGPU_SHADERS` | |
| `DASH_HUD_NOTIFY=1` | `XN_SYS_UI` to titles (off: blocks system UI) |
| `DASH_HUD_{DISABLE,NOIDLE,NODIM_SKIP,NODRAW,CHROME,MSGBOX_KEEP}`, `DASH_XAM_NO_BOOTBOX` | diag |
| `DASH_HUD_{RESOLVES,EVLOG,DUMP,STATS,DRAWRANGE,TEXDUMP,CALLERS,TRACE,LOOP_TRACE,D3D_TRACE,D3D_SEQ,D3D_SEQ2,D3D_SEQT,D3D_DEVDUMP,D3D_PROBE}` | traces `hud_front.cpp`, `hud_d3d_trace.cpp` |
| `DASH_TRACE_VD{,_SCAN,_DUMP}` | system buffer |
| `DASH_GUIDE_LEGACY=1` (host blade), `DASH_NUI_IMPORT_STATS=1`, `DASH_TEST_NUIHUB=s\|boot` (Kinect Hub without a gesture), `DASH_TEST_EC=s:Command[:param]` (tile command run by dash, `sub_92305AE0`, main thread), `DASH_GUIDE_TRACE`, `DASH_LOGON_TRACE` (`818B2BF8`), `DASH_WATCH_APPS` (`817E4B64`) | |
| `DASH_TEST_{MSGBOX,KEYBOARD,SIGNIN,CREATEPROFILE,GUIDE}=s` (`DASH_TEST_{MSGBOX,KEYBOARD}_WAIT` = s waited for closing, 60), `DASH_TEST_BUILDBOX=start\|fail\|progress\|status`, `DASH_TEST_ACHIEVEMENT=s:id[,id+id…]` (title mode: unlock through the title's own import, `+` = same call; ⚠ writes the profile's GPD: copy the data), `DASH_TEST_UI=s`+`DASH_TEST_UI_CALL="Import:a,b,w:txt;…"`, `DASH_TEST_PEEK=addr`, `DASH_TEST_NAV=s`+`DASH_TEST_NAV_PARAM=hex` (XAM launch data {+4 = param} + `0x80040016`), `DASH_TEST_XNOTIFY=s`+`_ID=hex`(default 6001A)+`_PARAM` (`XNotifyBroadcast` of recompiled XAM) | windows without pad |
| `DASH_RETURN_CHANNEL=0`, `DASH_AUDIO=nop`, `DASH_RETURNED_FROM`, `DASH_XENIA`, `DASH_AVATAR_EXE` | |
| `RT_LOG_THREADS`, `RT_LOG_DLLMAIN`, `RT_ALIAS_XEX_HEAPS` | runtime |

Repro: build then `DASH_DISPLAY=92 DASH_RUNS=d DASH_ENV="…" ./run_headless.sh 40 essai` (`input_test.sh` keys; `DASH_ROOT`; `DASH_ARGS=--log_flush_interval=1`; `DASH_GPU_ARG=` empty).

## ⚠ Pitfalls

- `/dev/shm` 64 MB (container): 4.5 GB arena → SIGBUS; runtime uses `memfd_create`.
- Read `ctx.lr/r3` at entry; PPC addresses via `lis/addi` (literal grep useless). `0x40…` objects = physical view (`TranslatePhysical`).
- gdb: `handle SIGSEGV nostop noprint pass`; watchpoint host alias (`182000D64`, not `192000D64`); ptrace forbidden → SIGINT to gdb.
- Stale runtime next to exe → "Enter Pass Code" (missing `d787e8fe`).
- `Partition1`/`game:` mask flash; `GAME:`≠`game:`.
- `.xexp` alone = delta, unusable (beside its `.xex`: applied, `jeux.md`). `common/` hooks linked into all Dashboards; XAM ones active only if caller in XAM.
- `XeKeysVerifyRSASignature`=TRUE (content SHA-1 verified; `8185A4C4`, `818BF0C0`). `XexLoadExecutable` (lr `818783AC`) reads empty name: ✗ make it fail before fix; `XexStartExecutable` (lr `8187A028`) on system thread.
- XAM single instance: ✗ per-title/process state.
- `ObReferenceObjectByName` (`kernel_stubs.cpp`): absent `\Device\…` → `C000000E`, other names `C0000034`. XAM polls `\Device\HdDvdRom` from boot (task `81885168` → `81884EF0` → `81883CB8`, no sleep); only `C000000E` ends it, else 30 s on 1 core (~106 000 calls). Side effect: HD DVD state `+12` stays 0, no notify `80010014` (timeout: 3 + notify; dash `921703E0` acts on 5/10 only). Other callers test the sign only. ✓ 27/12: spinning thread 1974 ticks @20 s → none; boot timing unchanged (≠ cause of the black screen).
- ✓ 14/12 bench: boot box `Unrecognized Disc` / `Game Error` (localised, ∉ drive): `DumpGetRawDumpInfo` bare `RT_EXPORT_STUB` → r3 = buffer ≠ 0 = "crash dump" → boot type 9 (`sub_81872230`) → `ProcessDump.Xex` (`\\SystemRoot` or `\\Device\\CdRom0\\ProcessDump`, per boot) absent `0xC000000F` → report `sub_818765F8`. Box kept, identified by cause (`src_xam_patch/xam_hud_trace.cpp` → `NoteBootErrorBox`), never composited, A repeated until scene depth ≤1. ⚠ Stub → 0: boot type 0 → `systemupdate.xex`, no `dash.firstuse`. ⚠ Report skipped: first Guide may stay invisible (depth stays 1).

## Coverage (stubs called, measured 17/12)

→ `xam_swap_reseau.md` (same section title).

## Open

- Still HLE, by blocker: launch (host processes); link-up path ✗ (virtual NIC = cable unplugged).
- Option 2 without B; creating profile with existing name "a" → "must begin with a letter" ("name taken" error code ? unmeasured).
- HUD: PS booleans (`+2780/+2790` ?, `CopyAlpha 817E59F0/817E5B70` ?), gamma, MSAA, clip; ~34 fps lavapipe (`ReadResolved`+`WaitIdle`) → wait vsync.
- Box text is live since 29/12 (`xam_box_legend.cpp`: hook `sub_819A53C0`, control `MessageText` filled by `sub_818F7F18` as at creation; `XuiTextElementSetText` → `80300016`, it is a control). Left: toast covers "Hide".
- Real `\Device\CdRom0`, media.
- ✓ 7/12 `XexModule::ReadImage` no longer does `BaseHeap::Reset` (emptied images, function tables and aliases of already-loaded modules; overlaps undetected); aliases already freed by `DestroyFunctionTable`, image by `Unload`. Bench `--suite` OK, `[sys] clamping alignment base=92EA8000` ×2 unchanged. ✓ 22/12 load on an occupied base refused before any write (`AllocateImage`: reserve, then commit; one combined call accepted it: signin + createprofile = 111 KB overwritten) → whoever drops a module must drop every reference: `XexLoadImage` keeps none of its own, title swap releases the handle of `dash.xex`.
- signin/createprofile/gamerprofile simultaneously impossible.
- ? « signed out » toast (bench 15/12, `DASH_LOGON_TRACE=1`): Guide X → Yes = `XamUserLogon` flags `0x29` (`hud.xex`, lr `913F9D80`); `sub_818B0200` queues `XNotifyQueueUI` 6-9 only if flag `0x20` clear (`818B0308`); Guide sign-out and Switch Profile (`XamUserLogonEx` `0x25` then `0x425`) pass `0x20` → no toast. Toast seen at switch (user memory) ✗ reproduced, ✗ measured on console. Probably by design (XAM-initiated sign-out, e.g. pad loss): no fabricated toast.

Old docs: `git show 9aed018:docs/{xam_recompile,xam_13604_compilation,xam_etat,avatar_hub}.md`.
