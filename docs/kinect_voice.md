# Kinect: mics, voice, sensor access

Split from `kinect.md`.

## Mics (02ad) and voice

| link | where | state |
|---|---|---|
| FW `audios.bin` (473088 B, LE header `CA77F00D`, v1.2.708, base `0x80000`, size `0x73800`, entry `0x80030`; RAM, reloaded at each power-on) | read at runtime in `SystemExtPartition/Content/0000000000000000/FFFE07DF/00008000/FFFE07DF00000001` (STFS) → copy `~/.local/share/xenondash/xam/natal/audios.bin`; `fwversions.txt` stays synthetic at 0 (anti-flash cam/motor); `DASH_KINECT_MIC=0` → audios.bin empty | ✓ bench: XAM sends 29 pages / 473088 B |
| Mca 8 `{+20 ptr, +24 n≤0x4000, +28 adr}` → cmd 3; Mca 9 `{+20 entrée}` → cmd 4 | `kinect_host`: loader iface 0, bulk `01`/`81`, cmd 24 B LE `{06022009, tag, n, cmd, adr, 0}`, resp 12 B `{0A6FE000, tag, statut}`; cmd 0 (`adr 0x15`, 0x60 B) = ROM version; FW active = ≥2 interfaces (same PID); already active → pages ignored | ? Deck |
| re-enumeration after cmd 4 | `AudioBringUp` (host thread): `WaitAudioFirmware(10 s)`, `StartAudio`, THEN `mca_counter++` (XAM polls Mca 23 ≤15 s); removal masked (`audio_loading`, +2.5 s); failure → counter advanced anyway (sensor w/o mic) | ? Deck |
| stream | iso IN `82` 16×16×524 B: `{u32 80000080, u16 canal, u16 len, u16 fenêtre, u16 ?, 512 o}`; channel 1 = processed 256×int16, 2..9 = mic (c−2)/2 ×int32, low/high half by parity; 60 B ignored; frame delivered on window change (16 ms); iso OUT `02` 16×16×76 B `{u16 fenêtre, u8 seq, u8 horodatage, 72 o nuls}` (cycle 128, sub-windows 43/43/42) | ? Deck |
| Mca 30 | `MicSubmit`: stream inactive → 0 (nothing); active → 0x103, queue; guest thread "Kinect stream" fills A[0] (512 B) / A[1..4] (1024 B), `+60..+76` bytes, `+92` tic, then callback `+16` (`81B2EAD0`: copy, `KeSetEvent([+96])`, frees) | ✓ compiles; ? byte order (guest BE; `DASH_KINECT_MIC_LE=1`) |
| tic `+92` | `dash::kinect_hle::RenderDriverTic` (= `XAudioGetRenderDriverTic`, 5.333 ms): t0 at 1st frame (multiple of 3) + windows (×3 if chip counts 1/frame), resynced if gap >48 | ? |
| pump | ⚠ dashnui fetches 1 slice per call of its MEC client `sub_9E574E78` (`XAudioRegisterRenderDriverMECClient({cb, ctx}, &h)`, init `sub_9E575B08`); w/o calls: 2 frames then nothing (Deck 6/12: 60 frames/s from sensor, 2 delivered) → guest thread "XAudio MEC" calls each client every 5.333 ms (XAM `819D9530` + dashnui); `DASH_NUI_MEC=0` disables | ✓ bench (mic icon in Hub); ? Deck |
| Deck 6/12 | ROM loader (empty version), 29 pages, re-enumeration 1 s, stream: 0 error, 11 packets rejected/3 s, 0 window lost | ✓ |
| replay | `DASH_KINECT_REPLAY=d` + `d/mic.bin` → 16 ms loop via `OnMicFrame` (Mca 9 w/o hardware) | ✓ bench: 62 frames/s delivered (test sound) |
| Mca 12 | `"Audios"` (else Mca 14 → 0x80004005) | ✓ |
| Mca 33 | chat mic mute (`XamVoiceMuteMicArray`): processed channel zeroed, 4 raw mics kept (recognition reads them) | ✓ |
| Mca 14 "CEMD" (angle 5, reset 6); Mca 1 (render reference, AEC) | success w/o effect (USB protocol unknown) | ✗ |
| Mca 32 | mic array status: +4 = 1 while mic stream active, +8/+12 = 0 | ✓ |
| recognition | dash + dashnui + NUIPACK `speech\{en-us,en-gb,es-mx,ja-jp}` (grammars `cfgp\` of dashnui: same 4); French = not in 13604, see « Speech locale » below | ✓ cause 26/12 |

Protocol: facts from libfreenect (`loader.c`, `audio.c`; Apache 2.0 / GPL v2), no code taken. XAM/dashnui map: Mca no., blocks, `sub_819DAAE8` states 7→9, `MicArrayCalibrate` (package absent → 2 tries then ignored).
Tuner audio calibration (Deck 6/12): `XamLoaderSetLaunchData {+4 0x3F}` + `XNotifyBroadcast 80040016` + `XamAppUnloadStack`; dash reads back → 0x490 (XAM loader state emptied) → main menu. Fix 1: copy taken at module call (`CallModuleImport`), served if state empty. Real cause: data `{+4 0x3F, +8 utilisateur, +12 nom du module 64 o (`dash.NuiTroubleshooter.lex` ou `dash.FieldCalibration.lex`), +76 taille 16, +80 "XDASHLAUNCHDATA"}` → `sub_92172D30` → `sub_92238028` → `sub_92174AA8` → `sub_9216BA28` (commands 0,1,2,41,63) → `sub_9216B740` → `XdfLoadXexFromCache(nom)`: extension not recompiled → msg, `XamAppUnloadStack`, home. ✓ `Dash.NuiTroubleshooter.lex` recompiled (module `Dash_NuiTroubleshooter`, base `0x9CB50000`, table `0x85700000`, 64 dash.xex imports): bench (`DASH_TEST_NAV=s DASH_TEST_NAV_PARAM=3F DASH_TEST_NAV_LEX=dash.NuiTroubleshooter.lex`) → "Kinect Tuner / Background Noise 1-5" ✓; test: `XamVoiceGetMicArrayStatus` (ordinal 792 = `sub_818CBA60`, not Mca 32) returns 2 if `[81C06A70]` = 0 → "Microphone not detected"; `[81C06A70]` written only by `sub_818CBA98` (capture routine, r3) → called by address (⚠ ordinal 793 = `0x818CBBD8`, other function) by thread "Kinect stream" at mic stream start/stop, if XAM 13604 (hub callback `0x819DBBE8`) → "Your background noise level is OK" ✓ bench, step 2 "Speaker Volume" shown; steps 2-5 (speakers → mics) ? Deck. `Dash.FieldCalibration.lex` ✓ recompiled, served (14/12); stops on `XeKeysGetKey` (console key, stub → box `80004005`).
Identity (6/12, gdb): dashnui reads `NUIPACK:\NuiIdentity{DbVersion.txt,PCA.bin.be,NN.bin.be}` (package `…08`) ✓; `NuiIdentity.bin.be` never opened; `XamCacheOpenFile` → 2 = no enrolled face ? ⇒ Sign in list empty ≠ missing DB.

Steps: `git show a3b684cf:docs/historique/kinect.md`.

### Speech locale (13604, measured 26/12)

- Chooser = dash `sub_9241BC68(language, country, live, &enum, &locale)`; offline (`live` 0): country = XC_LOCALE from `sub_92178518` (3/0x000E `0x22` FR → 12, `0x67` US → 36). English + 36 or 5 (Canada) → `en-us` 0; English + 35 → `en-gb` 2; Spanish + 22 → `es-mx` 3; Japanese + 20 → `ja-jp` 4; anything else → `80045059`. Live profile: online codes 103/16, 35, 71, 53.
- `80045059` → `sub_9241EDD8` returns before `NuipSpeechEnable` (dashnui `sub_9E55CF70`): no engine, no mic requests (no `micro :` line, frames counted `perdues`). The stream itself runs.
- Bench (rec6 + `mic.bin`, gdb): FR/FR → `sub_9241BC68(4, 12, 0)` = `80045059`, 0 `micro :`; English/US → 0, `NuipSpeechEnable`, `NuiSpeechStartRecognition`, ~62 frames/s. 15/12 « Xbox » ✓ = no 3/0x0009 stored (default English; FR stored from 19/12).
- User: Console Settings → Language and Locale → English AND United States / Canada / United Kingdom (English + France still rejected); whole UI turns English.
- French voice ✗ without a later Dashboard's model + grammars (dashnui already knows enum 5 = 1036 `speech\fr-fr\ai031036`, table `9E7351C0`). French UI + English commands = override of `sub_9241BC68`, ? grammar vs French labels, not decided.
- Deck 26/12 voice ✗ (user), not the accent: FR until 13:51 (no speech), then English + France (rejected), then + United States 13:52:00 → `micro :` frames from 13:52:01 but « coupé (Mca 33) » on build `1feb3713`, which zeroed the raw mics too (bullet below). ✗ sensor session since `b276fcac`.
- ? real words recognised on bench (`mic.bin` = test tone); ? real recognition with chat muted (Deck).
- Mca 33 sender = only `XamNuiEnableChatMic` (`818C7C28`): flag 0x8 of XCONFIG 7/0x0009, persisted, reapplied at every NUI init (`sub_819D97D8`, `XamNuiIsChatMicEnabled` false). Toggled by the Kinect Guide mic button (nuihud `sub_90105330`, `NuiGuide.MuteChatMic`). Deck 26/12: pressed 11:36 → we zeroed raw mics too → voice dead at every boot (also Tuner noise calibration). Bench ✓ (flag set, `rec6mic`, peek dashnui raw ring ≠ 0, processed 0).

## Sensor access without udev (AppImage)

Nodes root 0664 → `LIBUSB_ERROR_ACCESS`. `tools/appimage/kinect_access.sh` (AppRun): sysfs → if RW nothing; else prompt (kdialog/zenity/tty; 120 s, 60 Gamescope) Allow/Not now/Don't ask again; 1 elevation/session: `pkexec` (127 if absent) → `sudo -A` → `sudo`; root watcher (script passed to `sh -c`: root can't read FUSE) sets `setfacl u:<uid>:rw` on those nodes, re-watches 1 s (replug ≤1 s; host retries 2 s), stops 30 s after last `dash|avatar|xdgame|AppRun`. ✗ chmod/chown/install. Log `~/.local/share/xenondash/kinect-access.log`. Refusal → starts w/o sensor, remembered per session (`$XDG_RUNTIME_DIR/xenondash-kinect-refused`).
Plug in BEFORE launch. `XENONDASH_KINECT_ACCESS=auto|none|udev` | 1st word of `~/.config/xenondash/kinect-access`. `--install-udev` (`60-xenondash-kinect.rules`, lost on SteamOS updates ?), `--uninstall-udev`, `--kinect-check`.
Tests `test_kinect_access.py` (`XENONDASH_KINECT_{SYSFS,DEVFS,ELEVATE,ANSWER,UDEV_DIR}`).
Not hardware-verified: real ACL, pkexec Deck, Game Mode (✗ polkit agent), `deck` account w/o password.

