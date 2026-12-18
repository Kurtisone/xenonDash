# XAM, HUD, XUI 13604 recompiled (`dashboards/2.0.13604.0`)

Loaded in Dashboard process, native rendering. Bench measurements Nov 2026. Paliers A-N5 + dated fixes: `historique/xam_recompile.md`.

## Paliers (markers cited by code; narrative: `historique/xam_recompile.md`)

palier A XAM decoded + codegen · palier B black hub = function tables overlapping dash · palier C `function_table_base` · palier D hub with XAM · palier E import redirection · palier F `XamShowMessageBoxUI` accepted · palier G recompiled HUD + module imports · palier H virtual pad `XInputd*` · palier N2 native HUD rendering · palier N3 vk/createprofile, heaps 8/9 split, `regen_xam_modules.py` · palier N4 profile via XAM + STFS · palier N5 HUD boxes from host.

## Modules (`dash_manifest.toml` `[[modules]]`, 13)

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
| nuihud | `\sep\20352400\nuihud.xex` | | `85500000` | NUI HUD |
| Guide_NuiTroubleshooter | `\sep\20352400\Guide.NuiTroubleshooter.xex` | | `85600000` | |

`huduiskin.xex` = resources (`XamStrings.xus`), no code. `AvatarEditor.xex` = separate exe (`dashboards/2.0.13604.0/avatar`).
- +10 (14/12, table bases): `Dash.FieldCalibration.lex` 86200000, `Dash.Kiosk.lex` 86400000, `Dash.AttractionScreen.xex` 86500000, `dash.ExtraAVCodecs.xex` 86600000, `Dash.MP.Offline.lex` 86A00000, `livepack.xex` 86C00000, `Xam.Community.xex` 87600000, `Xam.LiveMessenger.xex` 87700000, `Xam.WordRegister.xex` 87800000, `natalsu.xex` 87900000; XEX copied into `assets/sep/` from the update. FieldCalibration loads, then needs `XeKeysGetKey` (console key, stub → box `80004005`). ✗ `BiometricSetup.xex` (base 92000000 = separate executable).

## Bases and tables

- XEX not relocatable. Shared base `90100000` → only 1 loaded at a time (like console).
- `function_table_base` (`[[modules]]` key added to codegen; default end of image): without it, XAM table at `81D50000` = `82000000-82477098` → overwrote dash.xex (FATAL import `92000D64`). Tables w/o PHYSICAL overlap (dash `82000000-82EA8000`, XAM `817E0000-81D50000`, HUD `813E0000-8142C000`).
- Heaps `0x8`/`0x9` split (`REX_ALIAS_XEX_HEAPS=1` = alias); else vk overlapped XAM (null jump tables, SIGILL "switch case out of range").
- `UnloadUserModule`: `recompiled_module_keys_` → XUI reload OK.

## Regeneration

- `python3 tools/regen_xam_modules.py` after any manifest/overrides change, then build. `--target` groups (codegen loads all XEX): {xam hud vk deviceselector ximecore signin dashnui dash_nuihub}, createprofile, gamerprofile, AvatarMiniCreator, nuihud, NuiTroubleshooter. ABSOLUTE manifest path (else fingerprint ≠ → CMake regenerates all). Then `xam_unimpl_patch.py` (crmove `81936D14`, crnot `81936D28`, vavguw `81B19A48`), `gen_module_xam_imports.py` (→ `src_hud/ src_xui/`), NUI: `gen_nui_dash_imports.py`.
- ⚠ standalone `rexglue codegen --target` overwrites `dll_targets.cmake` and `module_registry.cpp`: go through script.
- Overrides `overrides/<m>_overrides.toml` (manual) / `<m>_auto_overrides.toml` (written) via `tools/codegen_module.py`; XAM 16914 fn, 9 unresolved, 83 via pointer.
- CMake adds `generated/<d>/dash_register.cpp`; `ENABLE_EXPORTS ON` on `dash` (`xam_skip_device_auth`, `hudd3d_call`, `CallModuleImport`).
- `xam.xex` (XEX1 key): `tools/xex_rekey.py` (AES `cryptography`|libcrypto|python; `XEX_REKEY_AES=`) → retail; `assets/flash/xam.xex` AND root (`assets/xam.xex`); load code 2 = block hash (wrong key). Source `xeBuild-Data-13604.zip`. Version: `xexinfo` (`xboxkrnl v2.0.13604`).

## Loading (`dash_app_base.cpp`, `dash_xam_runtime.{h,cpp}`, `dash_xam_host.cpp`)

- `main.cpp` default `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`. Flash mounted before XAM; `Partition1 MU0 \Device\CdRom0`(empty) on `DASH_XAM_STATE` (`${XDG_DATA_HOME:-~/.local/share}/xenondash/xam`); `game:`=flash.
- Loaded on async system thread (`RunInSystemProcess`; `DASH_XAM_SYNC=1`). `KeGetCurrentProcessType`=2 if lr in XAM/HUD (`InXamImage`, `90000000-91800000`).
- Hook `XexLoadImage`: bare name → `game:\flash\<n>`; MiniCreator recognized under `\sep` and SystemExtPartition, other XEX refused.
- Resources: `XexModule::is_resource_module()`, `XexGetModuleSection`.
- XUI on demand: `8189BE20` (app 254) copies name to `81BFCAE8+224`, `81894210` `XexLoadImage(n,40000008)`, `818943E8` unloads; end `XamAppUnloadSelf`.
- `[[midasm_hook]]`: `818CD070` (`\Device\DeviceAuth` else `KeBugCheck(29)`) neutralized (`src/xam_neutralize.cpp`). XAM apps: table `817E4B60` (FC xlivebase FD uvbase FB xgi FA musicplayer F7 LiveMessenger F5 ximecore F4 Community F2/F3 avatar F8 cert), `818951C8`.
- `KeBugCheck(Ex)` logs then fatal (`14c5f205`).

## Dashboard import redirection (`common/src/dash_xam_redirect.{h,cpp}`)

- `REX_HOOK_RAW(__imp__N)` (`DASH_XAM_REDIRECT_HOOK`); `Dispatch` → XAM export same ordinal (`GetProcAddressByOrdinal`→`FunctionDispatcher::GetFunction`) same ctx, else HLE via `dlsym(RTLD_NEXT)` (⚠ `librexruntime.so` also exports `__imp__N`: recursion).
- Default: `XGetVideoMode XamUser{GetXUID,GetSigninState,Logon(Ex),CheckPrivilege,IsOnlineEnabled} XamShow{MessageBoxUI(Ex),KeyboardUI,SigninUI(p),CreateProfileUI,DeviceSelectorUI,GamerCardUIForXUID,GamerCardUI,GuideUI,AchievementsUIEx} XNotifyQueueUI` + `kAvatarImports` + `kNuiImports`; 13/12: `XamInput*`, `XGetAVPack XGetVideoStandard`, `XamLoader{GetDvdTrayState,SetLaunchData,TerminateTitle}`, `XamUserReadProfileSettings(Ex)`, `XamVoice*`, Live/friends `XamShow*UI` (full list: `Configure`). `DASH_XAM_REDIRECT` / `DASH_XAM_NOREDIRECT`. `XamUserGetName/GetGamerTag`, `XamProfile*`, `XamReadTileEx` (`dash_profile.cpp`, `dash_user.cpp`) → `DASH_XAM_FWD`.
- `XamUserReadProfileSettings(Ex)` + `Write` → XAM together (13/12, ✓ bench signed in: gamertag, gamer picture; old crash `7008004F` not reproduced). Stateless hooks → `DASH_XAM_FWD` (language, typeface, staging, audio flags, hive, common strings, title-id tests, sort); dash context → XAM in profile mode (was sensor only). ⚠ `FWD` ignores `DASH_XAM_NOREDIRECT`.
- Coupled groups, ✗ redirect one member: `XNotifyGetNext` + listeners (`GetNext` alone: 461 000 calls, black hub); content creators + `XamEnumerate`.
- Families (13/12, profile mode; `DASH_XAM_FAMILY`): content/storage/enumerators (`DASH_XAM_CONTENT=hle`), titles played + achievements + `XamReadTile` (`DASH_XAM_GAMES=hle`; old source `assets/profiles/<XUID>/*.gpd`, games write into XAM's profile). `XamEnumerate` routed by handle (runtime `XEnumerator` → HLE, else XAM). ✓ bench content; games family ✗ exercised beyond `XamReadTile`.
- Stays host: `XamContentLaunchImage*` (process launch), `XamContentCreateInternal`/`Close` for `xdlib_` packages only (XAM → 5 on another title's content), `XamLoaderGetLaunchData`, package-manager sites below. ⚠ `XamLoaderSetLaunchData` → XAM: host `LogLaunchData` sees nothing (log only).
- Notifications (13/12, `XamNotifications()`): listeners, `XNotifyGetNext`, `XNotifyBroadcast` = XAM; host events → `dash::xamredir::Notify` (dedicated guest thread → XAM `XNotifyBroadcast`); sign-in/setting/gesture/navigation rebroadcasts off. `DASH_XAM_NOTIFY=hle` = runtime queues. ✓ bench: sign in/out, `80040016` (= hle), suite. ✗ Guide gesture, storage `0xB` after profile create, Deck.
- ⚠ `CallXamExport` before XAM load must not cache "absent" (fixed 13/12).
- Rumble: XAM `XamInputSetState` → `XInputdWriteState(id, ?, XINPUT_VIBRATION*)`, was a runtime stub (games too); now `kernel_xinputd.cpp` (✓ bench `DASH_TEST_UI_CALL`, ✗ real pad).
- App `0xFA` (XMP: `XMsgInProcessCall XMsgSystemProcessCall XMsgStartIORequest(Ex)`) → XAM (`DASH_XMP_HLE=1`).
- Modules: generated `__imp__N` → `CallModuleImport` → XAM export, else `dlsym(RTLD_DEFAULT)`+warn; `xboxkrnl` = runtime.
- `dash.xex` imports w/o `common/` hook (12/12): weak `__imp__N` (`dash_xam_imports.cpp`, `gen_title_xam_imports.py --dashboard`) → `CallDashImport` → XAM export in profile mode (waits XAM ≤ 15 s), except `dashboards/2.0.13604.0/xam_hle.txt` (✓ 17/12: 332 xam imports → XAM, 29 left = `NetDll_WSA*` + BSD sockets, was 84 HLE). A/B: `DASH_XAM_IMPORTS=hle`, one name `DASH_XAM_NOREDIRECT`; log `[xamdash]` = 1st call, args → r3.
- ⚠ Real `XamGetSystemVersion` `20352400` (HLE: 0) ⇒ title takes `NetDll_XNetStartupEx` (runtime, = `XNetStartup`; stubbed → black screen at boot).
- ✓ bench 12/12: `--suite` + 28-capture walk (settings, storage, network, family, Guide sign-in, Live) = HLE. ✗ exercised: `XamUser*`, `XamProfile*` weak imports; Kinect, Deck. 13/12 batch ✓ `--suite` + 2 virtual pads; Deck ✗.
- Other `XamShow*UI` (→ XAM 13/12; runtime stubs before: residual r3). Offline results (`DASH_TEST_UI_CALL`): Marketplace, Games, Live signup/upsell, Nui hardware/troubleshooter → 0; friends, messages, invites, Nui friends/games/guide/signin/box → 5; parties, Gold, pass code → `0x57`. Never called offline.
- Signatures: `XamShowMessageBoxUI` 9 args (9th `r1+0x54`); `XamShowGuideUI(user)`.
- `XN_SYS_SIGNINCHANGED` rebroadcast HLE-side only with `DASH_XAM_NOTIFY=hle` (else XAM's own reaches the Dashboard).
- `XamIsUIActive` (17/12, palier C): XAM export alone (profile mode, XAM configured; `0x8189C358`); title mode = scene stack above rest (unchanged). HLE only before XAM link / export absent. A/B `DASH_UIACTIVE_HLE=1` = HLE ∨ `81BFCB8C`+164 (old), `DASH_UIACTIVE_SCENES=1` = HLE ∨ scene stack (older). Trace `DASH_UIACTIVE_TRACE=1` (`[uiactive]` per change: answer, mask +0, stack +36, word +164, caller).
  Measured (trace, bench): export = word `81BFCB8C`+164 at every change; HLE answer 0 everywhere (profile mode: all `XamShow*UI` → XAM, HLE dialog counter `xam_dialogs_shown_` never moves). Sites ✓ same answer sequence old/new: `9216F4C8` main loop, `923165D8` « wait open » / `923165F4` « wait closed » (hub Sign In > profile, no freeze), `9223853C` (resolution « keep settings » box, mask +0 `0x20`, 8-9 open/close cycles in 15 s both A/B).
- Package manager (14/12): `XamPackageManagerGetExperienceMode` (mode 2) / `GetFileSize` → XAM at every `dash.xex` site (HLE: `*pMode` unwritten, size r3 = name pointer → `BaseHeap::Alloc page count too big` in `sub_9223B910`). A/B `DASH_XAM_PACKAGES=hle`. "Customize Avatar" (`9231DC28`): 15556608 B.
- Kept out (r3 = 0): `921725B0` w/o sensor, `923216B0` w/o sensor or `DASH_FIRSTUSE=0`.
- First use (14/12, default = factory console): XConfig 7/`0x000C` bits 1 `nui`, 2 `vui`, 4 `legacy` absent → `sub_92170720` → `dash.firstuse.xex` (writes them itself; w/o sensor: `legacy` only); 3/`0x000C` `0x20000000` absent + sensor → Kinect OOBE (bit set by `dash.NuiFirstUse.xex`). Kept in `xconfig.toml`. `DASH_FIRSTUSE=0`: unstored 7/`0x000C` = 7, no OOBE (bench `banc.py` default).
- Finish of `dash.firstuse` = `XamLoaderLaunchTitleForReason(10)` → XAM reloads `dash.xex`; 2nd `XexLoadExecutable` of it → host relaunches process (`DashboardReload`, signed-in profiles via session).
- `XexGetModuleHandle(-1)` (= calling module) for every on-demand module (`kernel_nui_imports.cpp`); absent for `dash.firstuse` → `section://<module>,dashfirs#…` `80004005` (box).
- After `XamAvatarSetManifest`: manifest reread (`0x63E80044`) + `XN_SYS_PROFILESETTINGCHANGED`(E). Account looked up by XUID in slots 0-3 (not slot 0; else `80070525` on pad 2); same for `SyncHleProfileWithXam`.
- signin Live question (`90109110`, ret `9010917C`, string 1D): online XUID (account+28, `90109DB8`) and bit 4 of XCONFIG_USER_RETAIL_FLAGS (3/000C) zero (`90104F78`). Yes → bits 4|10000000 (`90109078`) + Live attempt. `LivePromptAnsweredNo` answers No (r9) w/o box; `DASH_LIVE_PROMPT=1` shows it. Bench: test online XUID, recompute CRC-32 `XDASHOBF`.

## Avatar editor

- `AvatarEditorOption2`: `XamLaunchAvatarEditor` (ord 2011) → exe `avatar` (base 92000000 = dash → separate process, supervisor `LaunchGame`).
- Dashboard writes `<DASH_XAM_STATE>/session.txt` (`dash_session.cpp`: 4 XUID, launch data `EPIX` 0x10C B: +4 user, +8 r4, +12 wstr); editor reads before title (`OnPostSetup`), replays `XamUserLogon(XUID[4],424)` (4 s). Save: `XamAvatarSetManifest` (GPD `63E80044`) → `XamLoaderSetLaunchData`+`LaunchTitleEx(NULL)` → `session.txt` (+1020 B return), quits, Dashboard relaunched and reconnects. No B at main menu.
- Exe: `DASH_AVATAR_EXE` | neighbor `avatar` | build `-avatar`. Absent → logged fallback option 2 `XamShowAvatarMiniCreatorUI(user,2)` (ord 1700, deferred: sync after `XamAppUnloadStack` → 5). signin (no avatar), createprofile, MiniCreator: signin/createprofile keep option 2; MiniCreator Y (« Customize ») → editor (✓ bench AppImage). Since version 13604 is announced, `dash.xex` may launch it by `XdfLaunchNewImageFromCache(AvatarEditor.xex, EPIX 0x10C)` (Deck log 13/12: refused) → same editor launch (✗ exercised on bench). MiniCreator w/o B (A/Y). Dev build `avatar` has no XAM modules beside it → test the AppImage.
- AppImage: `usr/bin/avatar` (⚠ absent → `make_appimage.sh` fails, `NO_AVATAR=1` to override; 6/12 AppImage built without → Customize Avatar = MiniCreator; `tools/xd build` builds it, `assets/AvatarEditor.xex` linked from `~/.local/share/xenondash/<version>/SystemExtPartition/20352400/`), relaunch `XENONDASH_EXE=avatar`, log `avatar.log`; shaders `shaders/avatar` (89/91 measured, 91/91 with patch 0010).
- Return to My Xbox: command 35 (`dash_return_channel.cpp`, `DASH_RETURN_CHANNEL=0` → Welcome); grey silhouette: `historique/xam_recompile.md`.
- ✓ 14/12 bench: garbled tile labels after an icon grid = stale resolve (`ngpu_core.md`). Hairstyle/Tops grid icons render; other grids ✗ checked, Deck ✗.

## Title swap, XAM resident (experimental: `DASH_TITLE_SWAP=1`, else inert; not default, see ⚠)

Target = console: one process, kernel+XAM stay, title unloaded/loaded (512 MB console: Dashboard ended to launch editor/game). Today 1 XAM per exe → with Dashboard kept alive, avatar stale after editor (✗ `XamUserLogon` logoff/logon refresh).

✓ 17/12 editor IN PROCESS (`DASH_TITLE_SWAP=1`): « Customize Avatar » → `SwitchTo(AvatarEditor)`: dash unloaded, `AvatarEditor.xex` loaded as title from `libdash_avatar.so`; « Save and Exit » (`XamLoaderLaunchTitleEx(NULL)`, `ChildMode`) → `SwitchTo(Dashboard)`. Same pid, XAM + profile kept. Launch data `EPIX` set in XAM loader (`SetXamLaunchData`), no session file. Falls back to separate process (`avatar` exe) if lib or `AvatarEditor.xex` missing (`EditorAvailable`).
- Build: `libdash_avatar.so` = avatar codegen (`avatar/generated/avatar`, entrypoint-mode, generated BEFORE Dashboard configure by `tools/xd build`) + `src_avatar/avatar_module.cpp` (`ReXModule_Register/GetImageInfo`, `XdAvatar_ResetTitle`) + `avatar_register.cpp` (missing from `sources.cmake`) + 3 profile files of native_gpu recompiled `avatar13604` (`xenondash_native_gpu_avatar`: `d3d_trace/null_gpu/front_profile`; rest (HUD, Guide, vk_backend) resolved from exe). `-Wl,-Bsymbolic --exclude-libs,ALL` + hidden visibility: `sub_92xxxxxx` names collide with dash's, each binds to its own code. ⚠ codegen of editor as `[[modules]]` of dash manifest refused (overlaps `dash` entry `92000000`).
- Runtime: `Runtime::DetachEntryImage/AttachEntryImage` (`FunctionDispatcher::UnregisterEntrypoint`: function table + thunk pool + memory table of dash image; image info kept by `Setup`), `Runtime::LoadRecompiledTitle` (`LoadUserModule` wires the lib, `SetExecutableModule`). ⚠ module image (editor 54 MB `92000000-9541C000`) freed only at last ref: `SetExecutableModule(nullptr)` after unload, else dash table `92EA8000` « overlaps pages already in use ».
- Per-title: `DASH_NGPU_SHADERS` `…/dash` ↔ `…/avatar`; facade `ResetTitle` of leaving title (dash: exe; editor: `dlsym XdAvatar_ResetTitle`, `dlopen RTLD_NOLOAD`); editor-only XAM imports appended to `DASH_XAM_REDIRECT` in `dashboards/2.0.13604.0/src/main.cpp` when flag on.
- Measured 17/12 (lavapipe, Xvfb, signed-in hub → profile → Customize Avatar → Save and Exit ×3): 6 reloads, editor rendered each time (avatar + menu), hub back signed-in, 0 `[error]`, 0 SIGSEGV; RSS 747/775/885 MB, threads 137/139/141 before audio fix.
- ✓ audio clients of the title unregistered at swap (`kernel_audio_guard.cpp` `UnregisterTitleClients`; ⚠ runtime max 8 clients (`kMaximumClientCount`), 1 leaked per title load → SIGSEGV in `AudioSystem::RegisterClient` (`FindFreeClient()` = -1) at the 4th editor load; cause of +2 threads/cycle). After: 6 cycles, 0 SIGSEGV, 0 `[error]`, threads 136 constant, RSS 702/734/733/790/783/804 MB (before: 703/722/819/crash).
- ✓ 18/12 RSS drift over swap cycles (lavapipe/Xvfb, hub → My Xbox → Customize Avatar → Save and Exit ×6, `/proc/<pid>/smaps`): `Pss_Shmem` (memfd) 190→200 MB (before 285→295), `Pss_Anon` 115→134 (before 128→200), RSS 531→576 (before 542→705), 0 `[error]`. Three fixes: (1) `mallopt(M_MMAP_THRESHOLD, 1 MB)` at startup (`dash_title_swap.cpp` constructor; env `MALLOC_MMAP_THRESHOLD_` wins; glibc dynamic threshold rose after each big free → arenas fragmented); (2) `memory::PunchHole` (`MADV_REMOVE`, RW forced if `EACCES`) in `BaseHeap::Release`, all heaps (`DeallocFixed` decommit = `MADV_DONTNEED` frees nothing on memfd; ~96 MB at 1st swap); (3) ⚠ ROOT CAUSE of the use-after-release that blocked (2): modules loaded BY the title (`SystemExtPartition`: `livepack.xex`, `dash.ExtraAVCodecs.xex`) stayed loaded at swap; reloaded Dashboard's `XdfLoadXexFromCache` returned the same module (handle `0x301FF000`) with life-1 statics pointing into freed arenas (`livepack` data `0x9F92A224` → dash pool `0x44…`) → worker thread `sub_92303780` read a zeroed vtable → `Unregistered call to 0x00000000` lr `0x92306468`. Fix: swap unloads them (`UserModulesSnapshot` + `UnloadUserModule`, before `ReleaseTitleAllocations`; `xam` + `hud` on `Partition1` stay resident). Without punch the stale data stayed readable → invisible bug.
  Method (reusable): `protect_on_release=true` does NOT fault on physical heaps (left RW on purpose, GPU) and the 4 KB `E0000000` releases were a red herring (title re-allocs same addresses); what worked: `[error]` trap → registers (`r3`, `r11=0`) → gdb at fault (`banc.py --gdb`, `handle SIG34 SIG35 nostop`) → scan guest space for the pointer value (holders → image range = which module). Residual: ~+2 MB/cycle memfd, anon noise ±20 MB (measure timing vs delayed `malloc_trim`). ✗ editor features (Change My Features/Style, save) not exercised; ✗ Deck, RADV. Cycle keys: `banc essai n --env DASH_TITLE_SWAP=1` → `~40 g ~6 Down ~2 Return ~8 Return ~14 Escape ~10` (hub) → per cycle `Up ~3 Right ~3 Return ~6 Down*2 ~2 Return ~40 Right*3 ~3 Return ~25 ~20`.
State 12/12 (bench), former reload-in-place behaviour: flag on → `dash.xex` reloaded in place (`common/src/dash_title_swap.cpp`). ✓ 3 reloads: XAM + signed-in profile kept, avatar renders, RSS 634/644/658 MB, threads 127→129. ✓ re-measured 17/12 (lavapipe, signed-in hub → profile → Customize Avatar ×3): 0 SIGSEGV, RSS 598/615/607 MB, threads 133, hub + avatar tile back each time. `DASH_TITLE_SWAP=0` = off (was: any value, even `0`, enabled it).
⚠ Not default yet: flag off = separate process (editor launch + relaunch of the Dashboard). Editor in process done (above); games ✗ (same mechanism: lib per title + facade profile).
Sequence: stop title threads → terminate notifications (guest system thread) → `XamAvatarShutdown` → `ngpu::ResetTitle` → free title guest memory → `malloc_trim` → unload/load exe → launch.
- Threads by `X_KTHREAD.process_type`: title 1 (entry `92…`), XAM system 2 (`81…`). Per-thread exit flag + waits sliced 50 ms (`XThread::EnableSlicedWaits`). ⚠ `TerminateTitle` = all guest threads + signals every object (XAM too). ⚠ `ReXApp` quits on title main-thread end unless `keep_alive_after_title`.
- ⚠ Notification `81872078` = XAM FULL shutdown (destroys its heaps, recreated only by entry point `81872460`→`818BAE80`): called → SIGSEGV `818EE808` (NULL critical section). Skipped; it was also the only avatar shutdown (else `XamAvatarInitialize` `8000FFFF` every other reload).
- Guest memory: freed = allocations whose kernel-import `lr` is inside the title image (`NoteTitleAllocation`); XAM's own stay.
- Host: without `malloc_trim` after `ResetTitle`, +250…700 MB RSS per reload (glibc retention).
- ✗ Not done: games in process (editor ✓ as library); title handles/objects not closed; `dashnui` child modules; Kinect/audio/input during swap; Deck.

## Network (virtual NIC)

- XAM network stack (`NetDll_*`, `XNetLogon*`, Upnp, XHttp, Xnp, Xml = XAM exports) talks to the kernel only through `xboxkrnl` `Nic*` imports; `runtime/src/kernel/xboxkrnl/xboxkrnl_misc.cpp` implements them (was `REX_EXPORT_STUB`: r3 residual). Offline machine: adapter present, cable unplugged, nothing sent/received; real host sockets (old HLE `xam_net.cpp`: `sendto` to `239.255.255.250:1900` reached the host) no longer used by `dash.xex`.
- `NicAttach(params, &handle)`: params `{[0] default (global `81BE49D8`+0, ?), [4]=26, [8]=ctx, [12]=recv `819240A0`, [16]=xmit done `81924158(ctx, pkt)`, [20]=link change `819241C0`}`; handle → `ctx+4` (opaque, `0x4E494301`); retained: ctx + xmit done. Recv/link callbacks never called. Boot 1× (`dash_recomp.43`, site `81924770`).
- `NicGetLinkState` = `0x10000`: bits `0x1` link, `0x2/0x4` 100/10 Mbps, `0x8/0x10` duplex, `0x20` media readable by `NicGetOpt`, `0x10000` adapter present (state machine `sub_8192CF40` does nothing without it; with it, link bit clear → state 0, flags `0x80000010`). `XNetGetEthernetLinkStatus` = link & ~`0x70000` if bit 0 else 0 → 0. ⚠ `common/src/xam_kernel_stubs.cpp` hooks `NicGetLinkState` (same value) and `NicGetStats` (72 B) too and wins at link (strong symbol); runtime copies = games/other consumers.
- `NicGetOpt(handle, opt, out, &size)` / `NicSetOpt(handle, opt, buf, size)`: only 10033, 10035 stored (4 B; sites `81923F00`, `81924270`, global at `81BE49D8` with `cmpxchg`); everything else `0xC0000002` → `XNetGetOpt` 10022 (`WSAEINVAL`; `0xC0000023` → 10040, `259` → 11002). `XNetGetOpt`/`SetOpt` forwards to NIC only 10032, 10034, 10035, 12000-12100 and `opt & 0x0CFF03FF == opt`; XAM answers the rest itself (11004 → 10022 as the HLE did). Gated by link `&0x20` (never true): `0x0D010204` (1/2/3 media), 11002, 11008 (speed bps, 100 Mbps = `0x5F5E100`), `0x0D010101/102/108/206`.
- `NicGetStats(-1, buf)`: 72 B zeroed (6 u64 + 6 u32). `NicSetUnicastAddress`, `NicUpdateMcastMembership`, `NicFlushXmitQueue`, `NicDetach` no-op.
- `NicXmit(handle, flag, frame, len, pkt)`: XAM does `ctx+164++` then (lock released) `NicXmit`; `ctx+164--` only in xmit-done callback → NIC drops the frame, queues the callback on the kernel DPC thread (`QueueDeferred` + `ExecuteDpc`, as `KeInsertQueueDpc`); without it `while (ctx+164 > 0) NicFlushXmitQueue` (detach) never ends. pkt: `[0]` data, `[4]` u16 size, `[8]` flags, `[16]` arg, `[20]` completion routine of sender. Measured 17/12: SSDP `M-SEARCH` of `NetDll_UpnpSearchCreate` (len 443 = 401 + 42), once per `menus` boot; `NetDll_UpnpSearchCreate` → `0x80074301`.
- ✓ bench 17/12 worktree, groups moved to XAM one at a time (`xam_hle.txt` = 29 left, then 0 with (3)): (1) `NetDll_Upnp*`, `Xnp*`, `XHttp*`, `Xml*`, `XNetLogon*`; (2) `NetDll_XNet*` (`XNetGetEthernetLinkStatus` 0, `XNetGetOpt` 11004 → 10022 as HLE); each: `xd run` 120 s capture = hub, `--suite menus` 10/10, `[error]` 0; 10/10 boots without hang. Network Settings screen (`Up Right*8 Return Return`, `Down*3 Return`): Wired/Wireless tiles, wired → "make sure an Ethernet cable is connected" box, `XnpLoadConfigParams` + `UpnpStartup` → XAM, 0 `[error]`.
- ✓ (3) `NetDll_WSA*` + BSD sockets → XAM (17/12; `xam_hle.txt` = 0 imports, `dash_xam_imports.cpp`: 361 routed, 0 HLE). Cause of former hang (measured, gdb `--gdb`, SIGINT, `global_critical_region::mutex().__owner`): `FunctionDispatcher::ExecuteInterrupt` (was `function_dispatcher.cpp:169`) held the global critical region for the whole DPC; "Kernel Dispatch" in DPC `8192F3D0` (XNet 200 ms timer) spun on its 1st `KfAcquireSpinLock(81C21710)` = `sub_81930B40`; `Main XThread` in `closesocket` (`sub_819117B8`, `mtmsrd` section) waited for the region while ? holding that lock; `sub_81924008` (xmit) re-takes it after `NicXmit`. Console: interrupts off = local CPU only, a DPC runs on another CPU.
  - Fix: `FunctionDispatcher::ExecuteDpc` (DPC body OUTSIDE the global region; same r3-r7 args + PCR TLS ptr zeroed/restored via `ExecuteInterruptBody`); users `KeInsertQueueDpc` (`xboxkrnl_threading.cpp`) + NIC xmit-done (`NicXmit`, `xboxkrnl_misc.cpp`). `ExecuteInterrupt` (GPU ISR, `graphics_system.cpp`) keeps the region: guest `mtmsrd r13` = `REX_ENTER_GLOBAL_LOCK` (recursive mutex), an ISR must not overlap a guest section with interrupts off. IRQL unchanged (`BeginDPCImpersonation` → `IRQL_DISPATCH`, `dpc_active`); DPC order unchanged (1 "Kernel Dispatch" thread, queue FIFO). A DPC body entering `mtmsrd` still takes the region as a thread. Queue/list accesses of `KeInsertQueueDpc`/`KeRemoveQueueDpc` keep `AcquireDirect` (shared `dpc_list`). Catch2 `FunctionDispatcher: ExecuteDpc runs while another thread holds the global region` (DPC completes while the region is held, ISR blocked, TLS restored).
  - Groups, each 10-12 boots × 30 s (`xd run`, log ≥ 553 lines, `[error]` 0, dash alive; before: ~1 in 2 hung at 316-324 lines): (a) `NetDll_WSA*` (`menus` 10/10); (b) `inet_addr socket setsockopt getsockopt ioctlsocket getsockname getpeername bind` 10/10; (c) `accept connect listen recv recvfrom select send sendto` 10/10, `NicXmit` 443 B warning once per boot (SSDP via DPC path); (d) `shutdown closesocket` 12/12 (original deadlock site). Final: `--suite menus` 10/10 (241 s, `[error]` 0), `xd run --secs 120` = Welcome tiles, 0 `[error]`. ✗ control with old dispatcher not re-run (cause = gdb measure above; absence of hang 32/32 vs ~50 % before). ? other DPCs in games (title mode) not measured.
- ✗ not exercised: online path (link up), `XNetStartupEx` of games (title mode), `XNetLogon*` callers, `NicGetOpt` `0x0D010204` family (link-up only), recv callback, `premiere`/`squelette` suites.

## HUD, input, profile, partition, Guide, Media

→ `xam_services.md` (palier N2 HUD rendering, palier H input, palier N4 profile/storage, extended system partition, Guide, Media).

## Variables

| var | effect |
|---|---|
| `DASH_XAM_MODULE` | 2 module+entry, 1 module |
| `DASH_PROFILE_MODE` | `xam`; ⚠ useless without MODULE ("OK" capture = HLE) |
| `DASH_XAM_STATE`, `DASH_XAM_REDIRECT`, `DASH_XAM_NOREDIRECT` | |
| `DASH_XAM_NOTIFY=hle` | notifications in runtime queues (comparison) |
| `DASH_XAM_IMPORTS=hle` | unhooked `dash.xex` imports → HLE (comparison) |
| `DASH_XAM_CONTENT=hle`, `DASH_XAM_GAMES=hle` | content / achievements family → HLE (comparison) |
| `DASH_XAM_SYNC`, `DASH_XAM_FIBER_FIX=0`, `DASH_XAM_INPUT_PATCH=0`, `DASH_XAM_GFXNOTIFY=0` | diagnostic (old behavior) |
| `DASH_XAM_PACKAGES=hle`, `DASH_XMP_HLE=1`, `DASH_VIDEO_DISCOVERY=0` | |
| `DASH_XEKEYS_STATUS=hex` | default 4 |
| `DASH_XAM_TRACE_MODULE=n`, `DASH_XAM_EXPORTS=ords`, `DASH_XAM_ALT=nom` | `[xamtrace]`; addresses; other module |
| `DASH_HUD_SHADERS`, `DASH_NGPU_SHADERS` | |
| `DASH_HUD_NOTIFY=1` | `XN_SYS_UI` to titles (off: blocks system UI) |
| `DASH_HUD_{DISABLE,NOIDLE,NODIM_SKIP,NODRAW,CHROME,MSGBOX_KEEP}`, `DASH_XAM_NO_BOOTBOX` | diag |
| `DASH_HUD_{RESOLVES,EVLOG,DUMP,STATS,DRAWRANGE,TEXDUMP,CALLERS,D3D_TRACE,D3D_SEQ,D3D_SEQT,D3D_DEVDUMP,D3D_PROBE}` | traces `hud_front.cpp`, `hud_d3d_trace.cpp` |
| `DASH_TRACE_VD{,_SCAN,_DUMP}` | system buffer |
| `DASH_GUIDE_TRACE`, `DASH_LOGON_TRACE` (`818B2BF8`), `DASH_WATCH_APPS` (`817E4B64`) | |
| `DASH_TEST_{MSGBOX,KEYBOARD,SIGNIN,CREATEPROFILE,GUIDE}=s`, `DASH_TEST_BUILDBOX=start\|fail\|progress\|status` (`_WAIT`), `DASH_TEST_UI=s`+`DASH_TEST_UI_CALL="Import:a,b,w:txt;…"`, `DASH_TEST_PEEK=addr`, `DASH_TEST_NAV=s`+`DASH_TEST_NAV_PARAM=hex` (XAM launch data {+4 = param} + `0x80040016`), `DASH_TEST_XNOTIFY=s`+`_ID=hex`(default 6001A)+`_PARAM` (`XNotifyBroadcast` of recompiled XAM) | windows without pad |
| `DASH_RETURN_CHANNEL=0`, `DASH_AUDIO=nop`, `DASH_RETURNED_FROM`, `DASH_XENIA`, `DASH_AVATAR_EXE` | |
| `REX_LOG_THREADS`, `REX_LOG_DLLMAIN`, `REX_ALIAS_XEX_HEAPS` | runtime |

Repro: build then `DASH_DISPLAY=92 DASH_RUNS=d DASH_ENV="…" ./run_headless.sh 40 essai` (`input_test.sh` keys; `DASH_ROOT`; `DASH_ARGS=--log_flush_interval=1`; `DASH_GPU_ARG=` empty).

## ⚠ Pitfalls

- `/dev/shm` 64 MB (container): 4.5 GB arena → SIGBUS; runtime uses `memfd_create`.
- Read `ctx.lr/r3` at entry; PPC addresses via `lis/addi` (literal grep useless). `0x40…` objects = physical view (`TranslatePhysical`).
- gdb: `handle SIGSEGV nostop noprint pass`; watchpoint host alias (`182000D64`, not `192000D64`); ptrace forbidden → SIGINT to gdb.
- Stale runtime next to exe → "Enter Pass Code" (missing `d787e8fe`).
- `Partition1`/`game:` mask flash; `GAME:`≠`game:`.
- `.xexp` = delta, unusable. `common/` hooks linked into all Dashboards; XAM ones active only if caller in XAM.
- `XeKeysVerifyRSASignature`=TRUE (content SHA-1 verified; `8185A4C4`, `818BF0C0`). `XexLoadExecutable` (lr `818783AC`) reads empty name: ✗ make it fail before fix; `XexStartExecutable` (lr `8187A028`) on system thread.
- XAM single instance: ✗ per-title/process state.
- ✓ 14/12 bench: boot box `Unrecognized Disc` / `Game Error` (localised, ∉ drive): `DumpGetRawDumpInfo` bare `REX_EXPORT_STUB` → r3 = buffer ≠ 0 = "crash dump" → boot type 9 (`sub_81872230`) → `ProcessDump.Xex` (`\\SystemRoot` or `\\Device\\CdRom0\\ProcessDump`, per boot) absent `0xC000000F` → report `sub_818765F8`. Box kept, identified by cause (`src_xam_patch/xam_hud_trace.cpp` → `NoteBootErrorBox`), never composited, A repeated until scene depth ≤1. ⚠ Stub → 0: boot type 0 → `systemupdate.xex`, no `dash.firstuse`. ⚠ Report skipped: first Guide may stay invisible (depth stays 1).

## Coverage (stubs called, measured 17/12)

Source: `dash.log` of banc `premiere menus squelette` + `tools/xd run` 120 s; `REX_STUB*` warnings `<name> STUB`; 46 names, 656 calls before palier B (XAM 366, kernel 130, other 160). ✗ per-export counters yet (palier A code); ✗ games (KA, Trials, Crackdown) measured.
- Before B, top: `NetDll_UpnpSearchGetDevices`/`NetDll_UpnpDoWork` 178 each (poll loop), `EtxConsumerFlushBuffers` 27, `XInputdFFDeviceControl` 23, `DrvSetSysReqCallback` 17, `IoDismountVolume` 16, `XeKeysGetKey`/`XeKeysExSetKey`/`XeCryptRotSumSha`/`DumpRegisterDedicatedDataBlock` 15, `AniBlockOnAnimation` 12, `NicGetOpt` 10.
- Non-STUB unimplemented: `Unimplemented XConfig ...`, `Unimplemented XLIVEBASE message ...` (X_E_FAIL), `NetDll_XNetGetOpt: option 11004`.
- ✓ 17/12 `REX_EXPORT_NOEFFECT(name, value)` = decoded no-op (r3 read at call sites in `generated/{dash,xam}`): `NetDll_Upnp{Startup,Cleanup,DoWork}` 0, `NetDll_UpnpSearchGetDevices` 0 + `*count=0`, `EtxConsumerFlushBuffers`, `XInputdFFDeviceControl`, `IoDismountVolume` 0. `Nic*` (13 stubs) → virtual NIC (« Network (virtual NIC) »).
- ✓ 17/12 palier B, 2nd batch (`--suite menus` 10/10 241 s, `premiere` 7/7, `xd run` 120 s = Welcome tiles, 0 `[error]`, 564 log lines; `STUB` names 31 → 3):
  - Return ignored or equal to old behaviour → `NOEFFECT 0`: `HalRegister{XamPowerDownCallback,SMCNotification,HdDvdRomNotification,BackgroundModeTransitionCallback}`, `HalFinalizePowerLossRecovery` (`cmplwi r3,0` at `81872438`: 0 = no recovery), `DumpRegisterDedicatedDataBlock`, `EtxConsumerEnableEventType` (`blt`), `AniBlockOnAnimation`, `XexShimLock`, `XexSendDeferredNotifications`, `XeKeysSetProtectedFlag`, `XeKeysExSetKey`/`ExSaveKeyVault` (`blt`; nothing kept), `XInputdSetRingOfLight`, `VdRegisterXamGraphicsNotification` (hook `common/src/kernel_video.cpp` reads r3 before the call), `VdEnumerateVideoModes` `0xC0000001` (3 sites ignore r3).
  - `XeKeysSecurityGet{Detected,Activated}` 0 = no violation (u64 masks; `& 0x1000` test at `81A14AF8` no longer armed by residual r3).
  - `XexVerifyImageHeaders` 0: ⚠ headers NOT verified (public keys absent, like `XeKeysVerifyRSASignature`); dash.xex `92332AA0` treats 0 as success (was residual pointer = failure branch), XAM `8187761C`/`818A6580` `blt`.
  - `XeKeysGetKey` keys 20/21 (console serial, 12 B; sites `9225F210`, `928A614C`, `81891FD8`, `818B3818`): 12 zero bytes + `*len=12` + 0; `XeKeysGetKeyProperties(20|21)` = 12 (low 16 bits = size).
  - `XeKeysExGetKey` (256/257/258) `0xC0000225`: same path as the zeroed buffer of the stub at `81A646B8`/`81A64718`/`81A647A0`. `XeKeysGetMediaID` `0xC0000013` (empty drive; 5 `blt` sites skip the disc, `8188ACB0` ignores). `DevAuthGetStatistics` 0 + `*count=0` (`8188C2D4` type 1 reads the count). `SataCdRomRecordReset` 0 + 60 zero bytes (counters +44..+59 summed into saturated u16 at `8188EC1C`/`8188EA94`/`8188AC54`). `NetDll_UpnpSearchCreate` `0x80074301` + `*handle=0` (r10; not reached since XAM serves `NetDll_Upnp*`). `XamPackageManagerFindPackageContainingIndexedXEX` no sensor `0x80070490` ? unmeasured.
  - `Drv{SetSysReq,SetUserBinding,SetContentStorage,SetDeviceConfigChange,SetMicArrayStart,SetAudioLatency}Callback` = `NOEFFECT(…, ctx.r3.u64)` (r3 = arg1 kept exactly, ⚠ 6/12 signin; `DrvSetSysReqCallback(0)` at `818C3058` returns r3 to its callers; kernel value ? undecoded).
- ✗ left as `STUB` (reason):
  - `XeKeysGetKey` 57 (RSA public key 272 B for `XeCryptBnDwLePkcs1Verify`, sites `8196CE84`, `81AB7728`, `81A628CC`, `9220FC2C`), 65, 66, 56: ✗ key fabricated; r3 = key id (> 0) never a failure (key 57 failure = invalid signature), buffer untouched, as before. The wrapper hook prints `XeKeysGetKey STUB - clé N absente` as witness.
  - `XeCryptRotSumSha(in1, n1, 0, 0, out20, 20)`: algorithm not derived (✗ firmware), only feeds the always-accepted RSA verify (key 57); output buffer untouched.
  - `DumpGetRawDumpInfo`: r3 must stay ≠ 0 = boot « crash dump » path (see « HUD, input… » 14/12 `Unrecognized Disc`); 0 → boot type 0 `systemupdate.xex`, no `dash.firstuse`; XAM `818722A4` then reads `*(buf+5)`.
  - Never reached on bench: remaining `Drv*` (`SetAutobind`, `GetContentStorageNotification`, `XenonButtonPressed`, `BindToUser`, `DeviceConfigChange`), ~480 other `xboxkrnl`/`NetDll_XHttp*`/`WSA*` stubs; `NicGetOpt` was already `REX_EXPORT` (virtual NIC), no stub.
- ⚠ bench 17/12 main checkout: `premiere` KO (pixels > 32: 0.17 %, worst zone 3.9), `squelette` timeout 590 s; cause unmeasured (? pre-existing). Worktree palier B (`xd test --tout`, catch2 `--runtime` OK): `premiere` 7/7, `menus` 10/10, `squelette` OK 99 s (1 `[error]` `STFS read 1 file table blocks`, allowed).

## Open

- Still HLE, by blocker: launch (host processes); link-up path ✗ (virtual NIC = cable unplugged).
- Option 2 without B; creating profile with existing name "a" → "must begin with a letter" ("name taken" error code ? unmeasured).
- HUD: PS booleans (`+2780/+2790` ?, `CopyAlpha 817E59F0/817E5B70` ?), gamma, MSAA, clip; ~34 fps lavapipe (`ReadResolved`+`WaitIdle`) → wait vsync.
- Box text frozen (`XuiTextElementSetText` ✗ tried); toast covers "Hide".
- Hub Achievements button not wired (`kActionAchievements`, `dash_guide_actions.cpp`); per-title unlock untested.
- Real `\Device\CdRom0`, media.
- ✓ 7/12 `XexModule::ReadImage` no longer does `BaseHeap::Reset` (emptied images, function tables and aliases of already-loaded modules; overlaps undetected); aliases already freed by `DestroyFunctionTable`, image by `Unload`. Bench `--suite` OK, `[sys] clamping alignment base=92EA8000` ×2 unchanged. ? reload of same module without `Unload` unmeasured (AllocFixed would refuse).
- signin/createprofile/gamerprofile simultaneously impossible.

Old docs: `git show edeedcf:docs/{xam_recompile,xam_13604_compilation,xam_etat,avatar_hub}.md`.
