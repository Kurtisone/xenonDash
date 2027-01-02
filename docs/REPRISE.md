# Resume

Open items only: done → delete (git keeps it).

## State (2026-12-29)

- AppImage `out/appimage/XenonDash-Kinect.AppImage` (main checkout, `tools/xd appimage`). Deck: `AppImage --diag`, logs `~/.local/share/xenondash/logs/`, `tools/xd log f`; `AppImage --checklist` → `tools/xd deck-report`.
- Always-on logs: `[gel]` (`dash.xex` wait loop), `[nui] trame de squelettes` (6 states, on change + every 60 s).
- Last Deck logs: 27/12 12:05-13:32 (`da30d3cc`, `f47790b9`; sensor 12:05-12:32). A session log also holds the output of the games and Dashboards it relaunched: count each line once.

## Open: Kinect on real sensor / Deck

Read the Deck log before any hypothesis. Skeleton → `kinect_skeleton.md` « Black view », `kinect.md` « Variables ». ⚠ Menu = light NUI `40000332`; full tracking = FIRSTUSE `4000011B`. Other work → `PLAN.md`.

1. Skeleton cadence with no game build running (user 01/01: slow during a build = acceptable). `[nui] calcul des tampons` target ≤ 11 ms. Dashboard met it on Deck 01/01 (median 9.4 ms). Left: inside games (Kinect Adventures 29-31 ms, ~10 skeletons/s). Next Deck log, build ≥ `59b25b67`: ≥ 2 min in KA, no build → GPU wait ≈ total confirms the cause, then design choice (`kinect_skeleton.md` « NUI cadence »).
   Guide hand cursor blinking (Deck 01/01): ✗ reproduced → open the Guide by gesture, read `[hud] curseur main … retiré` (`kinect_ui.md`). Gesture icon and cursor ring: fixed at bench, Deck to verify.
2. Tuner (user, Deck 27/12): Tracking calibration → picture turns white (CAUSE 18 fix in that build); mic calibration loops at step 3. `[kinect] image couleur` of the logged sessions: mean ≤ 66/255, saturation ≤ 0.5 % → ? white made after the sensor. Manual camera asks 32× 133.3 ms, reads back 7.88× 33.3 ms. → `kinect.md`, `kinect_ui.md`, `kinect_skeleton.md` CAUSE 18.
3. Kinect Sign in, hand raised → handles/cursor, profile pick, `EnrollForSignIn`; OOBE wave → `kinect_ui.md`.
4. Voice: 13604 has no French (4 locales only, `kinect_voice.md` « Speech locale »): French console → ✗ speech. Deck test: English + US/Canada/UK.
5. Dashboard presents/s during a game build: median 38 then 25 (27/12 KA; 26/12: 31); 27/12 back to 59 as soon as the KA build ended (26/12 « still 31 after it » not reproduced).
6. Profile of lone pad 2 missing from hub.
7. Kinect Hub (user, Deck 26/12): hand press on tiles (`kinect_ui.md`); avatar tile opens the pad editor, hand-controlled one expected (? Kinect mode not passed to the editor, unread); tiles missing (which: not stated; signed-out hiding → `kinect_ui.md`).

To verify on Deck (bench ✓). KA launch after an AppImage reopen, no Deck reboot: no floor sweep (`[kinect] sol repris`). Edit Profile > Avatar → editor; Guide « Xbox Dashboard » there → Dashboard. Once after update: shaders regenerated, games recompiled, network settings reset (`xam_swap_reseau.md`).
- Rendering since 27/12, bench ✓ (captures `DASH_NGPU_*` A/B in `ngpu_core.md`): alpha test function, texture LOD / gradients / point filter, sampler border + min level + filters forced by the shader, slope depth bias above 720p, D3D command buffers replayed in blocks; picture presented without CPU copy (log `présentation : images lues sur place`; black or torn → `DASH_NGPU_PRESENT_COPY=1`, compare `envoi_ms`).
- Crackdown (user 27/12: picture not right, fps drop on leaving the Agency, 21.6 img/s): 3 rendering causes fixed since (render scale 27/12, tile normals and interpolator link 28/12), CPU per frame lower (29/12); Still wrong → capture + log. « Trop clair » (streets white) fixed 31/12: CPU exposure copy-back (`jeux_generique.md`); street frame rate slightly lower at bench (28.5 img/s). Deck log 30/12: game ramp applied (32→49).
- Trials HD: mirrored band, flames/smoke offset above 1280x720, smoke through geometry, checkerboard at the Ski Jump crash (all fixed 27/12); « pixelated » shadow at times (? same dark tiles; still there → `DASH_NGPU_DATAGRID=1`); time + fault counter vanishing (✗ reproduced, `jeux_generique.md`).
- Trials Evolution launch (`STOP` fixed 29/12), race (white blobs + 16 img/s fixed 30/12, bench 27; dark picture: ? correct), Trials Fusion (`jeux_fusion.md`: colours of bike / rails / crates, exposure, no black frame while driving, frame rate, Dirt Derby outdoors), KA player detection (CAUSE 19) and occlusion queries (`jeux_ka.md`).
- Family Settings: limit applied to a game launch (`xam_services.md`); live text of the build box; XMA sound (clicks, drift).
- Recompile time with ccache (`jeux.md`): first builds 27/12 4.4 / 4.5 / 3.9 min (Trials HD, Evolution, Crackdown), ✗ measured on a second build. Runtime: guest exceptions, x86-64-v3 build.
- Common host shipped (31/12, `jeux.md`): log line `hote commun : version precompilee livree avec les outils` on each game build, skeletons/s and presents/s during it (items 1, 5).
- `[gel]` watches the main update only (31/12): any line = real freeze to read.
- Runtime waits (freeze, CPU; `technique.md` « Kernel and HLE »), Dashboard fence thread (`ngpu_core.md`).
- Runtime 26/12 (`technique.md` « Kernel and HLE »): game fluidity (fence every 1 ms), CPU/battery.
- Games: shared libs between games (`jeux.md`); « NO STORAGE DEVICE » → `[stockage]`; sign-in handed to titles, title settings saved, 1st Play of a disc image.
- Window mode followed by a game (Fullscreen chosen → game fullscreen; ✗ bench).
- Kinect: Tuner « Head not detected » (CAUSE 18).
- Dashboard: F6 (library rescan), profile/save deletion, Gamerscore glyph, Guide/boxes frame rate, avatar shadows, Media, resolutions.
- Recompiled-XAM paths (✗ HLE switch: compare with previous AppImage): Storage, Game Library, profile Customize/Switch, game names, package manager + first use (stuck: `DASH_FIRSTUSE=0`), post-sign-in freeze (`XamIsUIActive`), network start; Vulkan present bounded wait (Wayland).

## Open: Dashboard on PC

Screen tour 01-02/01 (bench, pad + Kinect replay rec6, 0 STOP; Kinect Settings / Tuner pages open). Console behaviour `?` for all three: check before changing.
- System Settings > Computers: A does nothing, no page, no log line.
- Music Library > Hard Drive > Songs and Genres, empty library: empty « Now Playing » (Albums: « No albums found »).
- Kinect mode: pad d-pad / A do nothing on the Kinect Hub tiles.
- ✗ toured: Xbox LIVE channel contents, Network test (bench: no cable), Media Center past intro, Kinect Sign In / Kinect ID (Hub tiles, item above).

## Deck validation checklist (✓ date = last verified on Deck; ✗ = never)

| item | state |
|---|---|
| Audio: mics + « Xbox » voice | ✗ 26/12 (cause known, `kinect_voice.md`; retry); ✓ 15/12 |
| Audio calibration | ✗ 27/12 loops at step 3 (user); ✗ 15/12 failed, cause ? |
| Skeleton cadence | ✗ 26/12 13/s (11:36) then 23/s (13:49, `1feb3713`) at 100 % tracked, ~60 presents/s; 27/12 `da30d3cc` 24/s (12:06:13) then 12/s steady until 12:09 at 100 %, 60 presents/s; 25/12 26/s once (`205532`); NUI frame = 1 per present(s) (?) |
| Wave → Hub | ✓ 26/12 (user) |
| Tuner / Sign in / OOBE wave | Tuner ✗ 27/12 (item 2), Sign in ✓ 15/12 (user), OOBE ✗ not tested |
| AppImage post-sign-in, Kinect Tuner settings, USB ACL | ✗ (Desktop + Game Mode) |
| Avatar editor | pad editor ✓ 26/12 (user); from Kinect Hub ✗ (wrong editor, item 7) |
| Kinect ID: tile by hand, face enrolment, recognition at sign-in | ✗ |
| Games: KA no recompile every launch (AppRun `wait_builds`) | ✓ 26/12 (user: 2nd launch) |

## ⚠ Traps → `banc.md`

- `dashboards/*/generated/**` regenerated: durable fix in `common/src`, `native_gpu`, `runtime/`.

User decisions: history keeps `dashboards/2.0.13604.0/avatar/generated/` (versioned `ecf8f69`, untracked 15/12; purge = force-push); forge archive `xenondash-sdk`.
