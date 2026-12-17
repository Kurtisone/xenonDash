# XAM services: HUD, input, profile/storage, system partition, Guide, Media (paliers N2, H, N4)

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

### 13604 update zip: file usage (inventory 16/12)

Measured: Dashboard boot 90 s `--log_level=trace` no sensor → Welcome ✓; Hub (replayed `rec6`) mounts `…01 …02 …08` only. VFS traces mounts only; ⚠ reads inside a package / `media:` not traced. Static: strings (ASCII/UTF-16BE) in decoded images of `flash/*.xex` + `sep/*.xex|lex` (`oddupd1-3`, `extender` not decodable by `rexglue dump-xex`).

| file | status |
|---|---|
| `…02` `AvatarAssetPack*.toc` | ✓ mounted at boot (`AvatarAssetPack:`), xam |
| `…01` ParityPack = `NATALDEVICEPACKAGE` | ✓ mounted with sensor (XAM natal device manager). `audios.bin` ✓ (`kernel_kinect.cpp:217`); `fwversions.txt` read by XAM; `2bl.bin pmc.bin detroit.bin NuiCam*.bin` = sensor firmware images for `natalsu.xex` (update): deliberately NOT sent to the user's sensor |
| `…01` `crown*.png milestone*.png` | dash/xam `crown%d.png` (`TENURE`: Live membership years) → needs Live profile, ✗ offline |
| `…08` NuiPack | ✓ `gmsodf`, `NuiIdentity{DbVersion,PCA,NN}` (`kinect_voice.md`); `speech/{en-us,en-gb,es-mx,ja-jp}` referenced dashnui/nuihub/Troubleshooters/firstuse, ? Deck; ✗ fr-fr |
| `…06` DashPack: `ThemesIndex` (0 B), `OobeIndex` (9 B), `Theme0-2/` (JPEG `Wallpaper1-4`; Theme1/2 PNG layers + `parameters.ini` `SphereColor`), `*.AvatarAnimation`, `ambient.xma`, `Nielsen.xma`, `sensorplace_TV.png` | ✗ never mounted in boot, Welcome, Hub. Manifest declares `ThemesIndex`/`OobeIndex`. dash `sub_92175C28` (called at each scene load: `DashLoading.xur` `92173648`, `92171E9C`) applies a theme only if the profile theme path (obj +264) is set: `dashpack://Theme%d` → `XamPackageManagerGetFilePath("ThemesIndex")` → mount name `theme`; else built-in skin. Theme picker = My Xbox blade → profile tile (signed in) → `Change Theme` (✓ reached 16/12): lists only `Xbox 360` (built-in), `Theme0-2` of the pack absent, `…06` still not mounted (no log line) → ? list source (ThemesIndex enumeration / unlock condition) unmeasured. Avatar animations: NuiFirstUse/firstuse/Kiosk (OOBE) |
| `su…` `$flash_xenon{c,jk}latin.xttp` | ✓ imported as `media:/XenonCLatin.xttp1`, `XenonJKLatin.xttp1` (`port_dashboard.py`); see Fonts |
| `su…` `xboxupd.bin crl.bin dae.bin` | ✗ useless: only `systemupdate*.xex` (flash updater) references them |
| `su…` `$flash_aac.xexp nomni*.xexp ximedic.xexp` | ✗ patches of modules resident in console flash (base absent) |
| `su…` `$flash_*.xex`, `$install_extender.xex` | ✓ (`xenondash_import.py`) |
| `mediasite.xzp` | ✓ in `20352400/` |

### Fonts: `.xttp1` (measured 16/12)

- XAM `sub_8189C980` (`8189CBC0` picks base `sub_8189C918`): patch path from `u16 [XboxHardwareInfo+14]` = `BldrFlags` (import slot `817E0460`): bit `0x1000` → `file://media:/Xenon{C,JK,SC}Latin.xttp1`, `0x2000` → `.xttp2`, none → base `.xtt` only. Loader `sub_8196CEF0` (`xttf` magic, 280 B header). Same bits pick `p1/p2` module-path suffixes (`81869E60`, `818DDBF8`, partition `20352400`).
- Runtime left BldrFlags = 0 → patch never applied. `FixKernelVariables` now sets `0x1000` if `flash/XenonCLatin.xttp1` exists; `DASH_BLDR_FLAGS=<hex>` forces (0 = off). Real value of a console ?
- Effect (Guide, capture): text wider (`Xbox Guide` 121 → 133 px), 1-2 px lower. Dashboard UI itself unchanged (own typefaces `media:/Xenon*Latin.xtt`, `dash_font_patch.cpp`; dash `dvdmedia:` DVD scenes also read `.xttp1/2`). Corrupted `.xttp` w/o flag: no effect.
- Bench `menus` with patched data: 7/10, KO exactly `guide signin signed_in` (Guide) → refs must be regenerated after importing `.xttp1`; w/o `.xttp1` 10/10.
- Base `.xtt` = 6770 copies (`port_dashboard.py`); whether the patch assumes that base ?

## Guide

G → `ShowXamGuide` → `XamShowGuideUI` (772, `81898630`) → gatekeeper `8189F0D0` → msg `20004117` app 254 (`8187B960`) → `8000000B/80000007` (req `402E9B80`, scene +4) → `8189BE20` (scene 21015) → `818A21B0("hud.xex")`. Gatekeeper refuses (5) if `81BFCAE8`≠0 → `ShowXamGuide` sets it to 0 for call duration. Opener requires `81BFCAE8`+172≠0, +176≠0, +216=0; set by HUD thread (`818A2F90`→`818A2C98`) with `XeKeysGetStatus=4`. Boxes closed on B. `DASH_HUD_DISABLE=1`: Guide accepted invisible.

## Media

XMP → XAM: `MediaSourceSelection.xur` (`dashcommon.xzp`) sends `0007002B` (HLE: `8007065B`, back to Welcome). Table `81893EE0` (`81C06F78-B8*id`), object `81C07688`.
- USB mass storage (16/12, `common/src/kernel_usbmass.cpp`): host removable mounts (`/run/media/$USER/*`, `/media/$USER/*`, or `DASH_MASS_DIR=d1:d2`; `DASH_USB=0` off) → `\Device\Mass0..2` (`HostPathDevice` read-only: nothing is ever written to the stick), hotplug = `poll(POLLPRI)` on `/proc/self/mountinfo` (event, no timer; ✓ measured in a user namespace). Chain (xam.xex RE): `DrvGetContentStorageNotification` buffer `+0xC` guest ANSI name, `+0x10` 1 arrive / 2 remove, `+0x14` type `0x10`; `DrvSetContentStorageCallback(81859768)` = `KeSetEvent(81BE0DE8)` (r3 left unchanged: ⚠ stub contract); XAM `8185C0E0` needs `ObReferenceObjectByName(\Device\MassN)` OK (`DashObNewBody`), rw `test.tmp` at root: refused (`0xC0000022`, read-only mount) → `8185BF10` kind 7 (write-protected), ✓ volume still scanned and listed, `Xbox360\Data0000` absent = plain stick, `default.xbe` absent → 0x80070002; `8185BF10` then broadcasts `0x8000000F` to XMP (`818D4808`). Runtime fix: `VirtualFileSystem::OpenFile` opens `\Device\X\` (device root; parent `\Device` not in VFS), needed by the XMP scan. Extensions `81A2D740`: video .wmv .avi .divx .m4v .mp4v .mp4 .mov .3gp .3g2; music .mp3 .wma .m4a .m4b; photo .jpg. ✓ bench: `Select Source` → `Portable Device` enabled, lists `bbb_360_1mb.mp4`, `Play` → black screen + spinner, ✗ playback. Measured 17/12 (trace in `dash_xam_redirect.cpp`, removed): after `Play` dash sends `0x7001C`, `0x70022`, `0x70057`, `0x70068`, `0x70013`, `0x70044`; `0x7002F` (start playback) only once at boot (source 0). `0x70057` = **get item path** (→ `818D5880` → `81A2F370` → `81A2D300` source lookup (`mgr 81C3C668 + 0xE8CC + 4*idx`, vfunc `+0x5C` state 5/1, `+0x58(req+4)` == 0) → source vfunc `+0x38` = `81A45468` (USB) → `81A49D50` → `81A2BF38`: volume path `\Device\Mass0\` at source `+0x1D5` + UTF-8 name); request `req` is a pointer in word 1 of the buffer `{0, req*, 0x10000, 0, out*}`, `req = {idx=7 (USB slot, state 5), id=1}`, item kind byte `req+0x236` = 1. ✓ it succeeds (r3 = 0, synchronous, no overlapped): output buffer `out+4` = `\Device\Mass0\bbb_360_1mb.mp4`. So XMP and the USB source are fine; the guest never opens the mp4 afterwards (no `NtCreateFile` on it), dash waits (spinner), repeats `0x70057` every ~11-18 s. Other facts: XAM opens `Content/0000000000000000/FFFE07DF/00040000/Bookmarks.dat` (STFS written by XAM, 40 KB; `ReadSTFS failed to read directory block at 0xD000` ✗ benign? unmeasured) then `IoDismountVolume` (stub); 5 system threads created; main thread polls `NetDll_UpnpDoWork`/`UpnpSearchGetDevices` (stubs, ~184 calls). Render thread spins at 100 % CPU presenting black frames (`Swap 9218EAB0`, graphics notification 1920x1080 from `sub_921A11A8`): consequence. `minimediaplayer.xex` never requested. Next: who consumes the path (dash side after `0x70057`: which XMsg/import starts decoding; `0x70068`/`0x70013`/`0x70044` meanings; UPnP/Bookmarks as blockers ?), gdb attach impossible (ptrace_scope 1), use `banc start --gdb` + `kill -INT <dash>` with a `--gdb-x` python script. `Downloaded Videos` = `\Device\Harddisk0\Partition1\mindex\mindex.xmi` DB (not `Content/…/00090000`: tried, empty), ✗ producer found. ✗ Deck, ✗ real stick.
