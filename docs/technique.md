# Technique : arbo, build, noyau, AppImage, Deck, versions

Recompilation statique : `runtime/` (dérivé ReXGlue ← Xenia : codegen `rexglue`, `librexruntime`) + XenonRecomp. Rien de MS au dépôt : fourni/régénéré localement.

## Arbo

| chemin | contenu |
|---|---|
| `common/` | lib OBJECT `xenondash_common` (requis : `REX_HOOK(__imp__…)` liés) : `DashAppBase` (flash, `OnPre/PostSetup`), profil, GPD/succès, contenu, entrées, audio muet, lanceur, redirection XAM, stubs noyau |
| `dashboards/<v>/` | projet ReXGlue : manifeste, `overrides.toml` (généré, ✗ éditer), `dash_overrides.toml` (manuel), 13604/17559 : `overrides/<module>_{,auto_}overrides.toml` par module XAM/XUI, `src/` (tout `*.cpp` compilé), scripts |
| `ngpu_core/` | noyau de rendu Vulkan générique (reprise Skate1Native sur plume `third_party/plume`) : textures, détuilage, formats, EDRAM, resolves, pipelines, shaders par clé de microcode ; ✗ dépendance runtime/jeu ; `ngpu_core/profiles/skate1` = front de référence, `ngpu_core/tools/replay` = rejeu hors ligne → `ngpu_core.md` |
| `native_gpu/` | lib OBJECT `xenondash_native_gpu` (dépend de `rex::runtime`, lie `ngpu_core`) : façades du D3D invité par version (`NGPU_PROFILE` 6770/13604/avatar13604 → `profiles/*.h` + `src/*_entries.inc`), crochets `d3d_trace.cpp`, GPU nul + relais de rappels `null_gpu.cpp`, HUD XAM `hud_front.cpp`, fenêtre SDL + Vulkan `vk_backend.cpp` ; aussi compilée par `tools/templates/game/` ; `NGPU_CORE=OFF` (6770) = ancien rendu `hooks_draw.cpp`, oracle |
| `games/<TitleID>/` | recettes ; `games.example.toml` |
| `runtime/` | ex-`xenondash-sdk` (fusionné avec historique 1/12) : `src/`, `include/rex/`, `resources/templates/`, `thirdparty/` (sous-modules FFmpeg, SDL, fmt…) |
| `tools/` | chaîne à plat : `xd`, `runtime.py`, codegen (`codegen_*`, `regen_xam_modules.py`, `gen_*_imports.py`, `port_dashboard.*`), banc (`banc*.py`, `framecmp.py`, `xkeys.py`, `*2png.py`), AppImage (`make_appimage.sh`, `appimage/`, `container/`), jeux (`recipe_build.py`, `game_library.py`), formats embarqués (`stfs`, `xex_*`, `xzp_alias`, `xcontainer`) ; `tools/re/` = analyses ponctuelles (désassemblage, graphe d'appels, couverture, inventaire, NAND, XZP, SPA) ; `tools/tests/`, `tools/templates/`, `tools/ghidra/`, `tools/kinect/`, `tools/d3d_signatures/` |
| `cmake/xenondash_runtime.cmake`, `tools/runtime.py` | build auto runtime → `out/runtime/` |
| `xenosrecomp/` | traducteur de shaders (sources intégrées, `ORIGIN.md`) |
| `firmware/<v>/`, `firmware/xebuild-<n>/`, `work/` | non versionnés |
| `symbols/2.0.13604.0/` | noms RE |

Partagé : `common/`, rendu, `tools/templates/dashboard/`. Par version : manifeste, bornes, `version_stubs.cpp`, `diag_hooks.cpp`, profils D3D. Dashboard ↔ XAM : redirection sélective d'imports.

## Build

Arch : `clang cmake ninja libxi gtk3 libxss libxtst libpulse alsa-lib libxkbcommon xorg-server-xvfb`.

```sh
git submodule update --init --recursive      # 1× (--depth 1 OK)
cd dashboards/2.0.13604.0                # assets/ requis
python3 ../../tools/regen_xam_modules.py     # codegen dash+XAM+XUI, 2-6 min
cmake --preset linux-amd64-relwithdebinfo && cmake --build --preset linux-amd64-relwithdebinfo -j12   # ~10 min
./run_headless.sh 40 essai                   # → runs/essai.png ; DASH_AUDIO=nop (common/src/null_audio.h)
```

- **Assets** (hors dépôt) : `assets/{dash.xex,flash/,sep/}` ; `sep/` : `Guide.AvatarMiniCreator.xex dashnui.xex nuihud.xex dash.nuihub.xex Guide.NuiTroubleshooter.xex Dash.NuiTroubleshooter.lex` (copies de `20352400/` de la MAJ ; sans le `.lex` le codegen échoue « DLL XEX not found »). Codegen refuse un symlink sortant d'`assets/`.
- **Runtime** : rien à lancer. `runtime.py ensure` appelé par configure Dashboard, `recipe_build.py`, `regen_xam_modules.py`, `port_dashboard.py`, `make_appimage.sh`. Empreinte sha256 (`src include resources cmake CMakeLists`, thirdparty internes, commits sous-modules, compilateur, options) vs `out/runtime/stage/fingerprint.json` → Ninja incrémental `out/runtime/build` (Release, `-march=x86-64-v2`) → `stage/` (`bin/rexglue`, `lib/librexruntime.so`, paquet CMake, headers). Cibles `rex::runtime`/`rex::rexglue` ; inclure le .cmake avant `generated/rexglue.cmake`. CLI : `ensure [--force] | status | fingerprint [--codegen] | test`. Log `out/runtime/build.log`.
- ⚠ changement de commit d'un sous-module : vu par l'empreinte, pas par les deps du configure → `runtime.py ensure`.
- `xd_runtime_beside(cible)` : `librexruntime.so` copiée près de l'exe (RUNPATH `$ORIGIN`, ✗ `LD_LIBRARY_PATH`). 1 runtime par copie : Dashboard, `libdash_*.so`, jeux mode titre.
- Empreinte `--codegen` (sans HLE noyau, audio, GPU, UI, entrées) = clé de cache des jeux ; retouche noyau → recompile sans codegen (~20 min épargnées ; `build.ok` porte l'empreinte complète).
- Codegen 1 module : `python3 tools/runtime.py rexglue codegen dash_manifest.toml` (⚠ `--target` isolé : voir `xam_recompile.md`).
- Outils à la demande : `tools/build_xexinfo.sh` (XenonRecomp `ddd128b` → `third_party/XenonRecomp`), `tools/build_xenosrecomp.sh` (compile `xenosrecomp/`, sous-modules requis).
- Historique runtime : `git log -- runtime/<p>` après fusion ; `git log <merge>^2 -- <p sans runtime/>` avant (anciens hash valides : `d787e8fe`, `6ae5586d`).
- Tests : `python3 -m unittest discover -s tools/tests` ; `runtime.py test` (`out/runtime/tests` ; 1/12 : 1700/1707, 7 échecs antérieurs : `chrono_test`, `OpenExisting`, `Depfile`, `vrsqrtefp128`).
- Logs build : `out/build/<preset>/logs/` ; `--log_level=trace`.

### Sans toolchain hôte (SteamOS) : podman

Image de base `localhost/xenondash-sdk-builder` (nom historique) :
```sh
podman build -t xd-builder:latest -f - . <<'EOF'
FROM localhost/xenondash-sdk-builder:latest
USER root
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libvulkan-dev libxkbcommon-dev xxhash vulkan-tools xvfb mesa-vulkan-drivers \
      librsvg2-bin fuse file gdb strace && rm -rf /var/lib/apt/lists/*
EOF
```
`tools/container/in_container.sh` : runtime+Dashboard+AppImage (dépôt monté au même chemin).

## Porter une nouvelle version

`tools/port_dashboard.sh firmware/<v> <v>` (`port_dashboard.py --help`). Procédure : `historique/technique.md`. 13604 : paquet `su20076000_00000000` sha256 `a2e9b70c…`, 3 itérations, ~4 min.

## XAM recompilé

13604 : `xam_recompile.md`. Prototype 17559 (module XAM du manifeste de `2.0.17559.0`, reporté) : `tools/codegen_module.py`, 19 972 fn, 906 imports noyau fournis ; `DASH_XAM_MODULE=1` charge, `=2` + entrée `0x81696AF0` (7 fils) ; bloqué : 1er fil lit `0x274` (singleton non init : `Harddisk0\Partition1`, `Flash`, `Mu`, stubs). Imports Dashboard liés au HLE à la compilation → servir par XAM = `REX_HOOK_RAW` + `XexModule::GetProcAddress`.

## Noyau et HLE : correctifs et causes

Archivés : `historique/technique.md`.

- Couverture noyau (`work/dash_coverage.tsv`, ⚠ ignore les surcharges de `common/src/kernel_*.cpp` : interposition ELF sur `librexruntime.so`, `REX_HOOK_RAW(__imp__N)`) : manques réels de `dash.xex` = diff coverage − surcharges ; variables (`XboxKrnlVersion`, `VdGlobalDevice`…) et `sprintf` ✓ déjà dans `xboxkrnl_module.cpp`/`_strings.cpp`.
- ✓ 6/12 runtime : `XeCryptDesKey/Ecb/Cbc` (DES simple, état = 16 sous-clés), `XeCryptHmacShaVerify` (recalcul + comparaison), `XeCryptBnQwBeSigVerify` = TRUE (comme `BnDwLePkcs1Verify`, ✗ clé MS), `NtDeleteFile` (VFS `DeletePath` ; absent 0xC0000034, refus 0xC0000022), `NtSetSystemTime` (0xC0000061, horloge hôte intacte), `KeSetPriorityThread` = `KeSetBasePriorityThread`.
- ✓ `REX_EXPORT_STUB_RETURN(…, 0)` au lieu de `REX_EXPORT_STUB` (r3 inchangé = retour aléatoire) : Hal{OpenCloseODDTray,RegisterPowerDownCallback,SendSMCMessage,RegisterSMCNotification,…}, XAudio{Begin/EndDigitalBypassMode,SetSpeakerConfig,SubmitDigitalPacket}, Vd{EnableClosedCaption,EnableHDCP,RegisterHDCPNotification,SendClosedCaptionData,SetCGMS/Macrovision/WSSOption,GetClosedCaptionReadyStatus}, Ani*, Etx*, Dump*, `KeEnterUserMode` ; ⚠ `Drv*Callback` laissés en stub (r3 résiduel = pointeur non nul lu comme échec par XAM ; retour 0 → `signin`/`signed_in` KO + fil principal 91 %, banc 6/12) ; `VdEnumerateVideoModes`/`VdGetDisplayDiscoveryData` = 0xC0000001.
- ✓ `LDI*` (LZX, lzxd persistant par handle) déjà dans `common/src/xam_kernel_stubs.cpp` (tableau de couverture faux). ✗ restent stubs : `XeCryptRotSumSha`, `XeCryptHmacMd5*`, `XeCryptBnQwNe{ModExp,ModExpRoot,ModInv,ModMul,RsaKeyGen}` + `XeCryptBnDwLeDh*` (✗ signature vérifiée, appelants : `DhModExp` 11) + `XeCryptBnQw_Swap{LeBe,DwQw}` (✗ sémantique vérifiée), `XeKeys*` (✗ clé fabriquée : échec), `XexLoadImageFromMemory`/`XexVerifyImageHeaders`/`XexTransformImageKey`, ~500 autres de `xboxkrnl` jamais atteints au banc (liste : `[gel]`/`STUB` du journal).
- ✓ Banc 60 s 7/12 : 48 `STUB` distincts → 43. Hooks `common/src/kernel_stubs.cpp` : `XAudioSetSpeakerConfig`/`GetSpeakerConfig` (valeur retenue, défaut `0x00010001`), `XAudioSetVoiceCategoryVolume` (0, sans effet), `XGetAudioFlags` (0 ? non mesuré), `XamContentRegisterChangeCallback` (0, rappel jamais appelé) ; `dash_launch.cpp` : `XamLoaderGetPriorTitleId` = `DASH_RETURNED_FROM` (hex 8 chiffres, sinon 0). `XamPackageManagerFindPackageContainingIndexedXEX` sans capteur → `0x80070490` ? (le journal garde « STUB », émis par le HLE avant le hook). ⚠ `Drv*Callback` restent stubs (retour 0 casse signin, `66cdf3c6`).

## Profil joueur, succès et contenu

6770 (HLE) : `historique/technique.md`. 13604 : XAM recompilé, `xam_recompile.md` « Profil / stockage ».

## Lancer des jeux (`common/src/dash_launch.cpp` ; suite : `jeux.md`)

- Registre `<game_data_root>/games.toml` (relu à chaque ouverture) : `[game.<TitleID>]` `name`, + `native="cmd"`(+`cwd`) | `xenia="p"` (`--dash_xenia`, `DASH_XENIA`, `[xenia] command`) | `recipe="dir|default.xex|ISO"` ; `type` (défaut `arcade`), `icon`/`spa`, `keep_ld_library_path`, racine `library = true` (« My Games »). Clé `disc` supprimée (21/11 : `XamLoaderGetMediaInfo` = aucun média, `DvdTrayState` 2, notif `0x8000000D` jamais).
- Déclencheurs : F5 (Back+Y), `XamLoaderLaunchTitle(Ex)` (TitleID dans le chemin), `--dash_launch=<ID> [--dash_launch_delay=5]`.
- Mécanisme : superviseur détaché (`/bin/sh -c`, nouvelle session), Dashboard `_Exit` (2 fenêtres Vulkan/2 pilotes audio bloquent) → `(unset LD_LIBRARY_PATH; cd cwd; cmd)` → relance même exe+args (sauf `--dash_launch*`) + `DASH_RETURNED_FROM=<ID>` ; code retour ignoré ; retour sur Games. Logs « LANCEMENT de », « superviseur : sh -c ». Hooks remplacent `LaunchTitle(Ex)` du runtime.
- 6770 (imports, disque, « My Games », ArcadeInfo.xml, profil/GPD HLE) : `historique/technique.md`.

## Contrôles (`common/src/dash_input.h`, remplace mappage runtime)

Manette SDL. Clavier QWERTY physique : flèches=croix, Entrée/Espace=A, Échap/Retour=B, X/Y, Q/E=LB/RB, 1/3=LT/RT, Tab=Back, P=Start (« Done »), WASD=stick G, Maj+flèches=stick D, G=Guide, F5 liste/F6 scan. `--keybind_a=Return,Space`.

## AppImage

`tools/make_appimage.sh 2.0.13604.0 [--no-strip|--no-build-tools|--no-toolchain]` → `out/appimage/XenonDash-Kinect.AppImage` (unique ; `tools/xd appimage` la copie en `~/XenonDash/XenonDash-Kinect-deck.AppImage` = fichier à transférer au Deck, renommage libre ; sans FUSE : `APPIMAGE_EXTRACT_AND_RUN=1`).
- Build embarqué : `out/build/linux-amd64-relwithdebinfo` (`out/build/native` seulement si CMakeLists a `option(DASH_NATIVE_GPU … ON)` : pas le cas de 13604, natif par définition de compilation) ; `BUILD_DIR=<nom|abs>`, `AVATAR_BIN=<p>`. Refus si Dashboard plus vieux que le runtime.
- Contenu : `usr/bin/{dash,avatar}`, `libdash_*.so`, `librexruntime.so`, AppRun, `.desktop`, icône, `games.example.toml`, import (`port_dashboard.py` extract/assets, `stfs.py`, `xex_resource.py`, `xzp_alias.py`, `xexinfo`, `dash_shaders.py`, `hud_shaders.py`, XenosRecomp, `dxc-linux`, `xxhsum`), chaîne de recompilation. 0 fichier MS. `appimagetool` exige `file`, `rsvg-convert`. Log liste « module recompilé embarqué ».
- Hôte : Python 3, GPU Vulkan, FUSE 2, MAJ 13604 officielle.
- 1er lancement : sans `~/.local/share/xenondash/2.0.13604.0/{dash.xex,.ready}` → chemin demandé (zenity/kdialog/console) → `xenondash_import.py` → shaders SPIR-V (~20 s) → `profiles/`, `games.toml` → lance `--game_data_root`. Options `--import p --modules d --shrdres-xam --reimport --data-dir --games-dir --regen-shaders --system-ext-only --help` ; `XENONDASH_DATA`.
- Tests : `tools/test_appimage.sh <v> xebuild-6770` (HOME temp), `dashboards/2.0.13604.0/e2e_natif.sh`.
- ⚠ usage perso : jamais versionner/publier (code MS traduit).

### Journaux / diagnostic

- Par lancement : `~/.local/share/xenondash/logs/xenondash-<date>-<pid>.log` (`latest.log`, 10 gardés) : en-tête (commit+empreinte `usr/share/xenondash/build`, système, glibc, Wayland/X11, `VK_ICD_FILENAMES`), stdout/stderr AppRun+import+Dashboard (`tee` sur fifo), code/signal (AppRun attend, ✗ `exec`), log runtime (`logs/.runtime-*`, `--log_flush_interval=1`).
- Signal fatal : `*** XenonDash : plantage, signal` + pile hôte (`common/src/crash_trace.cpp`, `DASH_CRASH_TRACE=0`) ; notification. `XENONDASH_NO_LOG=1` : ancien mode (`dash.log`).
- `--kinect-test` : `kinect_probe check` embarqué (après `kinect_access.sh ensure`) : caméra, profondeur 2 s, moteur, micros 3 s (firmware chargé depuis `xam/natal/audios.bin`, copie du Dashboard) ; code 0 = capteur complet.
- `--diag` : lance `XENONDASH_DIAG_SECONDS`=60, SIGTERM (SIGKILL +10 s) → `logs/diag-<date>.txt` (CPU, RAM, DRM, `vulkaninfo`, libstdc++, `--kinect-check`, données, shaders, lignes clés + log complet) = FICHIER À ENVOYER ; `-image.ppm` (image 600).
- Rendu toujours journalisé : surface, swapchain, 1re image, erreurs acquire/present, % pixels non noirs (images 1,10,60,300,900,/3600) ; fermeture attribuée (« Window close requested by the window system » vs « SDL quit request »).
- RADV+Wayland sans session (dev, Renoir) : weston 15 extrait dans dossier privé (paquets `weston libinput libevdev mtdev libwacom seatd libunwind lua libgudev`), `WESTON_MODULE_MAP`, `weston --backend=headless --renderer=gl --shell=kiosk-shell.so --debug` ; client `WAYLAND_DISPLAY SDL_VIDEODRIVER=wayland VK_ICD_FILENAMES=…/radeon_icd.json` ; capture `weston-screenshooter`. Xvfb+RADV impossible (✗ DRI3).

### Steam Deck

- Portabilité : glibc ELF abaissée à `GLIBC_2.2.5` (`tools/appimage/glibc_compat.py`, `GLIBC_MAX`), libstdc++ compat `usr/lib/compat`, toolchain `toolchain/real/bin` ; recompiler un jeu ⇒ SteamOS ≥ 3.9 : seuil d'avertissement glibc 2.41 (`GLIBC_MAX`) pour le Dashboard/runtime, 2.43 (`GLIBC_MAX_TOOLCHAIN`) pour `toolchain/` (`libcurl.so.4` de cmake exige `GLIBC_2.43` `__memset_explicit_chk`, sans version plus ancienne).
- Jeux depuis AppImage (`Play Game`, `--build-game <ISO|dir>`) : `toolchain/bin` (wrappers `LD_LIBRARY_PATH`, clang/lld/cmake/ninja/pkg-config) + `toolchain/sysroot` (headers glibc/Linux/libstdc++/X11/Vulkan/libusb/xxhash, crt, libs) ; AppRun : `CFLAGS/CXXFLAGS=--sysroot`, `LDFLAGS=-fuse-ld=lld`, `CMAKE_PREFIX_PATH`, `PKG_CONFIG_{LIBDIR,SYSROOT_DIR}`. Post-link `recipe_build.py:portable_bin` : copie libstdc++ compat (`XD_COMPAT_LIBS`, en tête de `LD_LIBRARY_PATH`), abaisse glibc (`XD_GLIBC_COMPAT`).
- Mode titre : `XD_XAM_LIBS=<AppImage>/usr/bin`, `XD_XAM_DATA=<données>` ; embarque `common/`, `13604/src`, headers libmspack, `runtime/src/kernel/*/export_table*.inc`, `out/runtime/stage` aux chemins du dépôt (✗ rebuild runtime). Cache `~/.local/share/xenondash/games/<ID>/<clé>/` (40 Go libres, `XD_MIN_DISK_GB`).
- Utilisation : Mode Bureau, AppImage + MAJ 13604 dans `~/XenonDash/`, `chmod +x` ; jeux dans `~/XenonDash/Games` (F6) ; Kinect branché AVANT (ACL temporaire, `passwd` requis pour `deck` ; Mode Jeu : `--install-udev`, → `kinect.md`) ; Steam : jeu non-Steam ; sans FUSE : `APPIMAGE_EXTRACT_AND_RUN=1 %command%`.
- Build 1/12 : 203 598 328 o (733 Mo décompressé, toolchain ~450), sha256 `d8b383fe…6108c9b`. Mesuré hors Deck : Kinect Adventures! construit depuis l'AppImage, `/usr/include` masqué : 66 077 fn, 793 shaders ✓. Mesures : `historique/{technique,reprise-2026-12}.md`.

## Versions

| v | état | notes |
|---|---|---|
| **13604** Kinect | prioritaire : XAM, natif, HUD, profil, Guide, avatar, jeux | 32 640 fn (10 non résolues, 407 par pointeur) ; `su20076000_00000000` avec `$flash_{dash,xam}.xex` ; ✗ `DASHUSER:\ThematicSkin`/`VisionEffect` |
| 6770 Blades | OK HLE, natif possible (`-DDASH_NATIVE_GPU=ON`), reporté | 24 669 fn ; XAM = base 1888 chiffrée+delta → HLE ; `shrdres.xzp` de 17559 converti ; 1 profil, ✗ écran connexion |
| 17559 Metro | palier 1 en HLE (UI, profil, Skate) ; XAM recompilé = module du manifeste, prototype ; reporté | 38 105 fn, 516 imports XAM, 284 noyau ; noms de fuseau vides (plantage Clock, cause ?) ; « Play Skate » → scène vide ; onglets ? |
| 9199 NXE | ✗ porté | dernière NXE (7357-9199) |

Règle : 1 version par interface (6770 Blades, 9199 NXE, 13604 Kinect, 17559 Metro), 1 dossier `dashboards/2.0.<v>.0/`, XAM recompilé partout, zéro variante (HLE de XAM = étape transitoire). Retirés 10/12 : 4532, 5759, 6717, 7258, variantes `13604-xam` (→ `2.0.13604.0`), `13604-avatar` (→ `2.0.13604.0/avatar/`), `17559-xam` (→ module XAM de `2.0.17559.0`) ; 2255 jamais porté (`.xexp` sur base 1888 chiffrée sans clé). Gelées (6770, 17559) : non reconstruites depuis 1/12. Données : `~/.local/share/xenondash/2.0.13604.0/` (AppRun renomme une fois l'ancien `2.0.13604.0-xam/`).
Blades : polices/flash via XeBuilds (`--flash-dir`).

## Inventaire / adresses

`tools/re/function_inventory.py <module> --summary|--find|--role|--top|--top-calls|--tsv|--json` (`dash xam dash/{hud,signin,createprofile,gamerprofile,deviceselector,ximecore,vk}`).
13604 : `9218EAB0` présentation (VdSwap), `921AE620` boucle rendu/événements (`ExCreateThread`, ctx `40004F18`), `92172B48` pilote d'image, `92173B80` entrée pompe, `9217F108` trampoline fil.

## Licences

GPL-3.0 (code Skate1Native ← UnleashedRecomp) ; MIT/BSD/zlib/Apache/LGPL compatibles, `ngpu_core/THIRD_PARTY.md`.
⚠ `TekRantGaming/Trials-ReVolution-Collection` : AUCUNE licence (vérifié 2/12), aucun accord → ✗ reprendre son code. Ses `sdk-patches/0001-0021` (entrés dans `runtime/` par les imports `3e7537e`/`9ffe3e4`) et notre portage Vulkan de ses correctifs (`72b3def`) retirés le 2/12. Reste : nos fichiers du fork (portage Linux, `xenosrecomp/` 0003). Historique de `main` (ici et `xenondash-sdk`) réécrit le 3/12 pour l’en retirer ; ⚠ tout clone antérieur : re-cloner, ✗ fusionner.
 Skate1Native/Trials = ReXGlue 0.10.0 `c94f5eb`, correctifs dans `runtime/` ; amont v0.12.0 non repris (`PLAN.md` Entretien).

## Problèmes connus

- 6770 `9222D378→9222D328` retour funclet `catch` ✗ ; exception C++ Dashboard fatale (✗ `RtlUnwind`).
- Lavapipe + GPU émulé : blocage fence après quelques onglets.
- ✗ `XboxKrnlBaseVersion` ; stubs `XGetAudioFlags`, `HalGetCurrentAVPack` (13604 : `kernel_video_output.cpp`), XMP HLE.
- 6770 : icônes partagées = XAM 17559.
- 13604 natif : ✗ ImGui (lanceur F5, succès) ; progression via boîte XAM.

Docs avant condensation : `git show edeedcf:docs/{technique,fusion_ports,inventaire_dashboard}.md` ; version prose : `git show acbf124:docs/<f>.md`.
