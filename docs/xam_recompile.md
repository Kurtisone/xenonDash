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
- `dash.xex` imports w/o `common/` hook (12/12): weak `__imp__N` (`dash_xam_imports.cpp`, `gen_title_xam_imports.py --dashboard`) → `CallDashImport` → XAM export in profile mode (waits XAM ≤ 15 s), except `dashboards/2.0.13604.0/xam_hle.txt` (network only). 361 xam imports; ~84 network stay HLE. A/B: `DASH_XAM_IMPORTS=hle`, one name `DASH_XAM_NOREDIRECT`; log `[xamdash]` = 1st call, args → r3.
- ⚠ Real `XamGetSystemVersion` `20352400` (HLE: 0) ⇒ title takes `NetDll_XNetStartupEx` (runtime, = `XNetStartup`; stubbed → black screen at boot).
- ✓ bench 12/12: `--suite` + 28-capture walk (settings, storage, network, family, Guide sign-in, Live) = HLE. ✗ exercised: `XamUser*`, `XamProfile*` weak imports; Kinect, Deck. 13/12 batch ✓ `--suite` + 2 virtual pads; Deck ✗.
- Other `XamShow*UI` (→ XAM 13/12; runtime stubs before: residual r3). Offline results (`DASH_TEST_UI_CALL`): Marketplace, Games, Live signup/upsell, Nui hardware/troubleshooter → 0; friends, messages, invites, Nui friends/games/guide/signin/box → 5; parties, Gold, pass code → `0x57`. Never called offline.
- Signatures: `XamShowMessageBoxUI` 9 args (9th `r1+0x54`); `XamShowGuideUI(user)`.
- `XN_SYS_SIGNINCHANGED` rebroadcast HLE-side only with `DASH_XAM_NOTIFY=hle` (else XAM's own reaches the Dashboard).
- `XamIsUIActive` = HLE ∨ `81BFCB8C`+164 (`DASH_UIACTIVE_SCENES=1` old).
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

## Title swap, XAM resident (experimental: `DASH_TITLE_SWAP=1`, else inert)

Target = console: one process, kernel+XAM stay, title unloaded/loaded (512 MB console: Dashboard ended to launch editor/game). Today 1 XAM per exe → with Dashboard kept alive, avatar stale after editor (✗ `XamUserLogon` logoff/logon refresh).

State 12/12 (bench): flag on → « Customize Avatar » reloads `dash.xex` in place (`common/src/dash_title_swap.cpp`). ✓ 3 reloads: XAM + signed-in profile kept, avatar renders, RSS 634/644/658 MB, threads 127→129.
Sequence: stop title threads → terminate notifications (guest system thread) → `XamAvatarShutdown` → `ngpu::ResetTitle` → free title guest memory → `malloc_trim` → unload/load exe → launch.
- Threads by `X_KTHREAD.process_type`: title 1 (entry `92…`), XAM system 2 (`81…`). Per-thread exit flag + waits sliced 50 ms (`XThread::EnableSlicedWaits`). ⚠ `TerminateTitle` = all guest threads + signals every object (XAM too). ⚠ `ReXApp` quits on title main-thread end unless `keep_alive_after_title`.
- ⚠ Notification `81872078` = XAM FULL shutdown (destroys its heaps, recreated only by entry point `81872460`→`818BAE80`): called → SIGSEGV `818EE808` (NULL critical section). Skipped; it was also the only avatar shutdown (else `XamAvatarInitialize` `8000FFFF` every other reload).
- Guest memory: freed = allocations whose kernel-import `lr` is inside the title image (`NoteTitleAllocation`); XAM's own stay.
- Host: without `malloc_trim` after `ResetTitle`, +250…700 MB RSS per reload (glibc retention).
- ✗ Not done: other title in process (editor/games as libraries; D3D facade per version = compile-time); title handles/objects not closed; `dashnui` child modules; Kinect/audio/input during swap; Deck.

## HUD rendering (palier N2)

XAM's own D3D9 2.0.2099.16. `native_gpu/profiles/hud_xam13604.h`: BeginVertices `819C8E38`, EndVertices `819C90B8`, DrawVerticesUP `819C90D8`, SetTexture `819C8C60`, SetVS `819C6BE8`, SetPS `819C69D0`, Resolve `819CA3E0`, submit `819CC490` (`VdSetSystemCommandBuffer`), frame `818A1368`←`818A1B58`←`818A2500`.
- ✗ PM4: `src_xam_d3d/xam_d3d_hooks.cpp` (+`xam_d3d_entries.inc` 1347 addresses `819B0000-819F0000`) strong `sub_` → `hudd3d_call` → `native_gpu/src/hud_front.cpp` (2nd `ngpu_core`). Target cleared before frame; submit ≤60 Hz.
- 852x480 → `ngpu::HudComposite` onto 1280x720 premultiplied alpha. `HudActive()` (16 px alpha≥8) suspends Dashboard input until release.
- Dimmed background: 1st draw (full quad, vs `509E…` ps `4D19…`, `ColorFactor` .22) skipped, factor applied to Dashboard within bbox (? vs console).
- `VdRegisterXamGraphicsNotification`/`VdCallGraphicsNotificationRoutines` (`kernel_video.cpp`): callback `818A04F8` msg 2 (`X_DISPLAY_INFO`) then 1, else NaN vertices. `VdQuerySystemCommandBuffer`=1.
- Overlay D1OVL (reg `1860-186B`, PM4 type0 in system buffer): toasts 244x90 bottom-center, no input.
- Kinect Guide gesture indicator (left arm at 45°): same plane, surface 360x361 window (0,304)-(360,665), plane enabled ~2 s. ⚠ Same physical address as 852x480 HUD (`1F488000`); plane disabled + surface window-sized → neither fullscreen composite nor `HudActive()` (`OverlayPlaneHidden`, `hud_front.cpp`); before 4/12: ring stretched ×3.6/×2 over whole screen.
- Shaders `tools/hud_shaders.py extract|translate`: 34 containers `102A0E0x` (29 PS 5 VS), 34/34 translated (measured 2/12); name = XXH3-64 of microcode vfetch at 0; `DASH_HUD_SHADERS`.
- HUD runs from frame 2 (loading chrome unrequested; `DASH_HUD_CHROME=1`).
- XAM embeds D3D9 2.0.2099.16 and XUIRNDR 13604; `hud.xex` w/o D3D. Frame `818A1368`: free loop ~2400/s no vsync; `XuiRender` `8186F398`; `VdSetSystemCommandBuffer` descriptor = PHYSICAL address; HUD device `40870700`. Tuner: 9 containers `102A0E0x` added to hud part of import.

## Input (palier H, `common/src/kernel_xinputd.cpp`)

- XAM: `DrvSetUserBindingCallback(818AD898)`; host thread calls (handle, id=`10000001+N`, type 0, removal, &port), N=`InputSystem` slot (MnK keyboard=user 0). Slot 0 announced at boot; 1-3 on connect (poll 250 ms, port=slot), removal r6=1 after 1 s. Port per handle `818AD508`, table `81BFD948` (`+8+8*(7*port+type)`). `XInputdReadState(id)`=`GetState(id-10000001)`.
- `src_xam_patch/xam_input_patch.cpp` on `818C4240`: (1) virtual pad if XAM answers `48F` + flag `80000000`, (2) merge others (buttons OR, triggers max, sticks max; `DASH_XAM_INPUT_MERGE=0`). Reason: HUD UI reads only its user's port (`818C63E8`).
- Guide button: `dash_input.h` enables SDL `guide_button` (`DASH_GUIDE_BUTTON=0`); `dash_guide_front.cpp` reads users 0-3 → `XamShowGuideUI(user)`.
- Dashboard reads via HLE (`ANY_USER` 0-3); HLE keystrokes flushed when HUD has focus. Test `tools/xkeys.py` `XKEYS_HOLD=0.12`.
- Virtual pads: `DASH_TEST_PAD_FIFO=<fifo>` + `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1` (`dash_test_pads.cpp`): `attach 0`, `detach 1`, `1 down 1|0` (a b x y back guide start ls rs lb rb up down left right), `1 axis lx 20000`. Ordinal = plug-in order.
- Pad arrival: word `81BE1E10`. `XGetVideoMode` = ordinal 977.

## Profile / storage (palier N4)

- XAM writes CON `Content\<XUID>\FFFE07D1\00010000\<XUID>`; minimal STFS driver `kernel_stfs.cpp`, volume = `<game_data_root>/profiles/<XUID>/` (others `.stfs/`). `StfsControlDevice`: 0 begin write, 1 end, 2 verify, 3 digest (36 B SHA-256), 4 commit, 5 state. Packages readable by this kernel only.
- `Account` 24 B (`XDASHOBF`, len, CRC-32) + plaintext (`kernel_obfuscate.cpp`); HMAC-SHA-256 random local key `<état>/local_console.key` (`kernel_localkey.cpp`); offline XUID `0xE…` (`818AFAD0`). ✗ fabricated console key. Reset: delete `profiles/<XUID>` + `Content/<XUID>`.
- `dash_auto_profile`=false: without profile empty gamertag, success.
- Storage: HDD capacity/free = host filesystem of `\Device\Harddisk0\Partition1` (`HostPathDevice`, 16 KiB clusters; name `Hard Drive`; ODD not enumerated). Lists = XAM's enumeration of `Content/<XUID>/<title>/<type>/` (✓ bench: profile, library games, sizes, thumbnails). `DASH_XAM_CONTENT=hle`: `dash_content.cpp` lists (+ content of `profiles/<XUID>/Content`; virtual profile outside XAM mode; move/copy refused).
- Storage list: `dash.xex` enumerates once at boot; re-reads only on `XN_SYS_STORAGEDEVICESCHANGED` 0xB (measured 13/12: 0xA, 0xE, 0x11, 0x02000007, 0x02000009 ✗). XAM's own broadcasts did not reach it under runtime listeners (? with XAM listeners, unmeasured) → host `Notify` 0xB after `XamProfileCreate`, at HLE sync (✓ bench 4 → 5 items; Deck ?). Diag: `DASH_TEST_XNOTIFY_HOST=1` (broadcast to `dash.xex`; `_ID` = list `a,b,c`, 6 s apart).
- Profile delete (13/12, ✓ bench, signed in or not). `XamProfileDelete(r3=device 1, r4=XUID)`: signs out/forgets, returns 0, erases no file (⚠ XUID in r3 → `0x8007048F` not connected). Dialog: « Profile Only » → `XamContentDeleteInternal` on the package (dash `sub_922DA7E0`): host calls XAM, removes package + `profiles/<XUID>` except `Content/`; « and Items » → `XamProfileDelete` (hook `dash_content.cpp`): XAM, then `Content/<XUID>`, `.stfs/<XUID>`, `profiles/<XUID>`; XUID 0 (shared) kept.
- Library games (`dash_library.cpp` `SyncPackages`, before each enumeration): header `Content/0000000000000000/<TID>/<type>/xdlib_<TID>` + volume `.stfs/…/xdlib_<TID>/{ArcadeInfo.xml,icon.png}`; stale `xdlib_` removed. Game Library + Storage ✓ bench. Delete Game removes the header until next launch / library change (✗ measured).
- ⚠ XAM header checks (else item +0x1FA bit 1 = corrupt: « ! » in Storage, hidden from Game Library): signature = local HMAC of SHA-1[0x22C,0x344); SHA-1[0x344,0xA000) at 0x32C; content size +0x34C must be < 4 GiB and ≤ file − 0xA000 (`sub_8185E1F8`) → left 0, XAM takes file size (`sub_81860B18`) → sparse file of game size.
- ⚠ VFS tree built at mount: host-written file absent from directory listings → create through `Entry::CreateEntry`.
- Volume manager of HLE mode: thumbnail = game icon (header +0x1712/+0x1716 sizes, +0x171A/+0x571A images), size = `recipe` source else `cwd`.
- « Sign In » tiles (13/12, ✓ bench): per XUID `XamReadTile(type 10)` (`profiles/<XUID>/tile_64.png`, XAM's chosen picture, also used top right) and `XamUserReadProfileSettingsEx(0x10040006, 0x63E80044)`; other accounts served from their `FFFE07D1.gpd` (`UserProfile::SetOtherResolver`). ⚠ `…Ex` guest ABI: r9 flags, r10 size pointer (runtime had them swapped → every call `0x57`).
- Aggregate item (512 B) +0x158 = game name (library, else header +0x1691): group title in Storage (`sub_922D3268`; empty → « Unknown Game »); type 0x6/0x7xxxx read metadata +0x1691 instead.
- Switch profile: same slot keeps signin state → host `XN_SYS_SIGNINCHANGED` on XUID change (✓ bench: back to My Xbox).
- Bench ✓: "No Profiles Found" → createprofile + vk → `XamProfileCreate` → Logon → My Xbox; restart "1 Profile Found". XMB gamertag: HLE sync (`760dc82`). `DASH_TEST_SIGNIN`.

## Extended system partition

- signin calls MiniCreator if `XamPackageManagerGetFileSize` ≠0; index `system.manifest` (signed). `MountSystemExtPartition`: `<données>/SystemExtPartition` on `\Device\HostSystemExtPartition` + link (NullDevice would mask); `XboxKrnlVersion` = Dashboard.
- `xenondash_import.py:build_system_ext` from `$SystemUpdate` (root manifest; `FFFE07DF0000000{1,2,6,8}` → `Content/0000000000000000/FFFE07DF/00008000/`; `Xna_TitleLauncher.xex` → `32000100/`; rest → `20352400/`), atomic via `.new`. Repair: `AppRun --system-ext-only`.

## Guide

G → `ShowXamGuide` → `XamShowGuideUI` (772, `81898630`) → gatekeeper `8189F0D0` → msg `20004117` app 254 (`8187B960`) → `8000000B/80000007` (req `402E9B80`, scene +4) → `8189BE20` (scene 21015) → `818A21B0("hud.xex")`. Gatekeeper refuses (5) if `81BFCAE8`≠0 → `ShowXamGuide` sets it to 0 for call duration. Opener requires `81BFCAE8`+172≠0, +176≠0, +216=0; set by HUD thread (`818A2F90`→`818A2C98`) with `XeKeysGetStatus=4`. Boxes closed on B. `DASH_HUD_DISABLE=1`: Guide accepted invisible.

## Media

XMP → XAM: `MediaSourceSelection.xur` (`dashcommon.xzp`) sends `0007002B` (HLE: `8007065B`, back to Welcome). Table `81893EE0` (`81C06F78-B8*id`), object `81C07688`.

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

## Open

- Still HLE, by blocker: `NetDll_*`/`XNetLogon*` (XAM stack needs `Nic*`, empty → virtual NIC to write); launch (host processes).
- Option 2 without B; creating profile with existing name "a" → "must begin with a letter" ("name taken" error code ? unmeasured).
- HUD: PS booleans (`+2780/+2790` ?, `CopyAlpha 817E59F0/817E5B70` ?), gamma, MSAA, clip; ~34 fps lavapipe (`ReadResolved`+`WaitIdle`) → wait vsync.
- Box text frozen (`XuiTextElementSetText` ✗ tried); toast covers "Hide".
- Hub Achievements button not wired (`kActionAchievements`, `dash_guide_actions.cpp`); per-title unlock untested.
- Real `\Device\CdRom0`, media.
- ✓ 7/12 `XexModule::ReadImage` no longer does `BaseHeap::Reset` (emptied images, function tables and aliases of already-loaded modules; overlaps undetected); aliases already freed by `DestroyFunctionTable`, image by `Unload`. Bench `--suite` OK, `[sys] clamping alignment base=92EA8000` ×2 unchanged. ? reload of same module without `Unload` unmeasured (AllocFixed would refuse).
- signin/createprofile/gamerprofile simultaneously impossible.

Old docs: `git show edeedcf:docs/{xam_recompile,xam_13604_compilation,xam_etat,avatar_hub}.md`.
