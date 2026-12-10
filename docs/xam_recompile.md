# XAM, HUD, XUI 13604 recompilés (`dashboards/2.0.13604.0`)

Chargés dans le processus du Dashboard, rendu natif. Mesures nov. 2026 au banc. Paliers A-N5 et correctifs datés : `historique/xam_recompile.md`.

## Paliers (repères cités par le code ; récit : `historique/xam_recompile.md`)

palier A XAM décodé + codegen · palier B hub noir = tables de fonctions superposées à dash · palier C `function_table_base` · palier D hub avec XAM · palier E redirection des imports · palier F `XamShowMessageBoxUI` acceptée · palier G HUD recompilé + imports des modules · palier H manette virtuelle `XInputd*` · palier N2 rendu natif du HUD · palier N3 vk/createprofile, tas 8/9 séparés, `regen_xam_modules.py` · palier N4 profil par XAM + STFS · palier N5 boîtes HUD depuis l'hôte.

## Modules (`dash_manifest.toml` `[[modules]]`, 13)

| module | chemin invité | base | table | rôle |
|---|---|---|---|---|
| xam | `game:\xam.xex` | `817E0000` (+570000) | `84000000` | apps système, profils, UI, session |
| hud | `game:\flash\hud.xex` | `913E0000` | `84800000` | boîtes, Guide (1133 fn) |
| vk | `…\flash\vk.xex` | `917D0000` | `84900000` | clavier virtuel |
| signin | `…\flash\signin.xex` | `90100000` | `84A00000` | connexion / No Profiles |
| createprofile | `…\flash\` | `90100000` | `84B00000` | nom de profil |
| gamerprofile | `…\flash\` | `90100000` | `84C00000` | carte joueur |
| deviceselector | `…\flash\` | `916D0000` | `84D00000` | non essayé |
| ximecore | `…\flash\` | `91680000` | `84E00000` | IME, non essayé |
| Guide_AvatarMiniCreator | `\sep\20352400\Guide.AvatarMiniCreator.xex` | `90100000` | `84F00000` | choix avatar |
| dashnui | `\Device\Harddisk0\SystemExtPartition\20352400\dashnui.xex` | `9E490000` | `85000000` | NUI (`kinect.md`) |
| dash_nuihub | `…\20352400\dash.nuihub.xex` | `9CE80000` | `85400000` | Kinect Hub |
| nuihud | `\sep\20352400\nuihud.xex` | | `85500000` | HUD NUI |
| Guide_NuiTroubleshooter | `\sep\20352400\Guide.NuiTroubleshooter.xex` | | `85600000` | |

`huduiskin.xex` = ressources (`XamStrings.xus`), pas de code. `AvatarEditor.xex` = exe séparé (`dashboards/2.0.13604.0/avatar`).

## Bases et tables

- XEX non relocalisables. Base `90100000` partagée → 1 seul chargé à la fois (comme console).
- `function_table_base` (clé `[[modules]]` ajoutée au codegen ; défaut fin d'image) : sans, table XAM en `81D50000` = `82000000-82477098` → écrasait dash.xex (FATAL import `92000D64`). Tables sans recouvrement PHYSIQUE (dash `82000000-82EA8000`, XAM `817E0000-81D50000`, HUD `813E0000-8142C000`).
- Tas `0x8`/`0x9` séparés (`REX_ALIAS_XEX_HEAPS=1` = alias) ; sinon vk recouvrait XAM (tables de saut nulles, SIGILL « switch case out of range »).
- `UnloadUserModule` : `recompiled_module_keys_` → rechargement XUI OK.

## Régénération

- `python3 tools/regen_xam_modules.py` après tout changement manifeste/overrides, puis build. Groupes `--target` (codegen charge tous les XEX) : {xam hud vk deviceselector ximecore signin dashnui dash_nuihub}, createprofile, gamerprofile, AvatarMiniCreator, nuihud, NuiTroubleshooter. Chemin ABSOLU du manifeste (sinon empreinte ≠ → CMake régénère tout). Puis `xam_unimpl_patch.py` (crmove `81936D14`, crnot `81936D28`, vavguw `81B19A48`), `gen_module_xam_imports.py` (→ `src_hud/ src_xui/`), NUI : `gen_nui_dash_imports.py`.
- ⚠ `rexglue codegen --target` isolé écrase `dll_targets.cmake` et `module_registry.cpp` : passer par le script.
- Overrides `overrides/<m>_overrides.toml` (manuel) / `<m>_auto_overrides.toml` (écrit) via `tools/codegen_module.py` ; XAM 16 914 fn, 9 non résolues, 83 par pointeur.
- CMake ajoute `generated/<d>/dash_register.cpp` ; `ENABLE_EXPORTS ON` sur `dash` (`xam_skip_device_auth`, `hudd3d_call`, `CallModuleImport`).
- `xam.xex` (clé XEX1) : `tools/xex_rekey.py` (AES `cryptography`|libcrypto|python ; `XEX_REKEY_AES=`) → retail ; `assets/flash/xam.xex` ET racine (`assets/xam.xex`) ; code chargement 2 = hash de bloc (mauvaise clé). Source `xeBuild-Data-13604.zip`. Version : `xexinfo` (`xboxkrnl v2.0.13604`).

## Chargement (`dash_app_base.cpp`, `dash_xam_runtime.{h,cpp}`, `dash_xam_host.cpp`)

- `main.cpp` défaut `DASH_XAM_MODULE=2`, `DASH_PROFILE_MODE=xam`. Flash montée avant XAM ; `Partition1 MU0 \Device\CdRom0`(vide) sur `DASH_XAM_STATE` (`${XDG_DATA_HOME:-~/.local/share}/xenondash/xam`) ; `game:`=flash.
- Chargé sur thread système async (`RunInSystemProcess` ; `DASH_XAM_SYNC=1`). `KeGetCurrentProcessType`=2 si lr dans XAM/HUD (`InXamImage`, `90000000-91800000`).
- Hook `XexLoadImage` : nom nu → `game:\flash\<n>` ; MiniCreator reconnu sous `\sep` et SystemExtPartition, autres XEX refusés.
- Ressources : `XexModule::is_resource_module()`, `XexGetModuleSection`.
- XUI à la demande : `8189BE20` (app 254) copie le nom en `81BFCAE8+224`, `81894210` `XexLoadImage(n,40000008)`, `818943E8` décharge ; fin `XamAppUnloadSelf`.
- `[[midasm_hook]]` : `818CD070` (`\Device\DeviceAuth` sinon `KeBugCheck(29)`) neutralisé (`src/xam_neutralize.cpp`). Apps XAM : table `817E4B60` (FC xlivebase FD uvbase FB xgi FA musicplayer F7 LiveMessenger F5 ximecore F4 Community F2/F3 avatar F8 cert), `818951C8`.
- `KeBugCheck(Ex)` journalise puis fatal (`14c5f205`).

## Redirection imports Dashboard (`common/src/dash_xam_redirect.{h,cpp}`)

- `REX_HOOK_RAW(__imp__N)` (`DASH_XAM_REDIRECT_HOOK`) ; `Dispatch` → export XAM même ordinal (`GetProcAddressByOrdinal`→`FunctionDispatcher::GetFunction`) même ctx, sinon HLE via `dlsym(RTLD_NEXT)` (⚠ `librexruntime.so` exporte aussi `__imp__N` : récursion).
- Défaut : `XGetVideoMode XamUser{GetXUID,GetSigninState,Logon(Ex),CheckPrivilege,IsOnlineEnabled} XamShow{MessageBoxUI(Ex),KeyboardUI,SigninUI(p),CreateProfileUI,DeviceSelectorUI,GamerCardUIForXUID,GamerCardUI,GuideUI,AchievementsUIEx} XNotifyQueueUI` + `kAvatarImports`. `DASH_XAM_REDIRECT` / `DASH_XAM_NOREDIRECT`. `XamUserGetName/GetGamerTag`, `XamProfile*`, `XamReadTileEx` (`dash_profile.cpp`, `dash_user.cpp`) → `DASH_XAM_FWD`.
- Restent HLE : `XamUserReadProfileSettings(Ex)/Write` (redirection plante, `7008004F` lu en pointeur) sauf synchro gamertag.
- App `0xFA` (XMP : `XMsgInProcessCall XMsgSystemProcessCall XMsgStartIORequest(Ex)`) → XAM (`DASH_XMP_HLE=1`).
- Modules : `__imp__N` générés → `CallModuleImport` → export XAM, sinon `dlsym(RTLD_DEFAULT)`+warn ; `xboxkrnl` = runtime.
- Autres `XamShow*UI` : hook sans redirection = `REX_EXPORT_STUB` (r3 résiduel, aucune fenêtre ; runtime n'a de vraie UI que boîte, clavier, sélecteur). Si redirigés (`DASH_TEST_UI_CALL`) : Marketplace, Games, Live signup/upsell, Nui hardware/troubleshooter → 0 ; amis, messages, invitations, Nui amis/jeux/guide/signin/boîte → 5 ; parties, Gold, code accès → `0x57`. Jamais appelés hors ligne.
- Signatures : `XamShowMessageBoxUI` 9 args (9e `r1+0x54`) ; `XamShowGuideUI(user)`.
- `XN_SYS_SIGNINCHANGED` rediffusé côté HLE (Dashboard écoute les files runtime).
- `XamIsUIActive` = HLE ∨ `81BFCB8C`+164 (`DASH_UIACTIVE_SCENES=1` ancien).
- « Customize Avatar » (`9231DC28`) : `XamPackageManagerGetExperienceMode` (ret `9231DC44`) / `GetFileSize` (`9231DC64`) → XAM pour cet appel seul (mode 2, 15 556 608 o) ; ailleurs HLE (global ⇒ ouvre AvatarEditor au boot).
- Après `XamAvatarSetManifest` : manifeste relu (`0x63E80044`) + `XN_SYS_PROFILESETTINGCHANGED`(E). Compte cherché par XUID dans slots 0-3 (pas slot 0 ; sinon `80070525` en manette 2) ; idem `SyncHleProfileWithXam`.
- Question Live de signin (`90109110`, ret `9010917C`, chaîne 1D) : XUID en ligne (compte+28, `90109DB8`) et bit 4 de XCONFIG_USER_RETAIL_FLAGS (3/000C) nul (`90104F78`). Oui → bits 4|10000000 (`90109078`) + tentative Live. `LivePromptAnsweredNo` répond Non (r9) sans boîte ; `DASH_LIVE_PROMPT=1` la montre. Banc : XUID en ligne de test, recalculer CRC-32 `XDASHOBF`.

## Éditeur d'avatar

- `AvatarEditorOption2` : `XamLaunchAvatarEditor` (ord 2011) → exe `avatar` (base 92000000 = dash → processus séparé, superviseur `LaunchGame`).
- Dashboard écrit `<DASH_XAM_STATE>/session.txt` (`dash_session.cpp` : 4 XUID, launch data `EPIX` 0x10C o : +4 user, +8 r4, +12 wstr) ; éditeur lit avant titre (`OnPostSetup`), rejoue `XamUserLogon(XUID[4],424)` (4 s). Save : `XamAvatarSetManifest` (GPD `63E80044`) → `XamLoaderSetLaunchData`+`LaunchTitleEx(NULL)` → `session.txt` (+1020 o retour), quitte, Dashboard relancé et reconnecte. Pas de B au menu principal.
- Exe : `DASH_AVATAR_EXE` | `avatar` voisin | build `-avatar`. Absent → repli journalisé option 2 `XamShowAvatarMiniCreatorUI(user,2)` (ord 1700, différé : synchro après `XamAppUnloadStack` → 5). signin (sans avatar), createprofile, MiniCreator (Y) gardent option 2. MiniCreator sans B (A/Y).
- AppImage : `usr/bin/avatar` (⚠ absent → `make_appimage.sh` échoue, `NO_AVATAR=1` pour passer outre ; AppImage du 6/12 construite sans → Customize Avatar = MiniCreator ; `tools/xd build` le construit, `assets/AvatarEditor.xex` relié depuis `~/.local/share/xenondash/<version>/SystemExtPartition/20352400/`), relance `XENONDASH_EXE=avatar`, log `avatar.log` ; shaders `shaders/avatar` (89/91 à la mesure, 91/91 avec patch 0010).
- Retour vers My Xbox : commande 35 (`dash_return_channel.cpp`, `DASH_RETURN_CHANNEL=0` → Welcome) ; silhouette grise : `historique/xam_recompile.md`.
- Reste : icônes de grilles vides/brouillées malgré `XamPngDecode` OK (côté textures XUI ? ; resolve recadré : `ngpu_core.md`).

## Rendu HUD (palier N2)

D3D9 2.0.2099.16 propre à XAM. `native_gpu/profiles/hud_xam13604.h` : BeginVertices `819C8E38`, EndVertices `819C90B8`, DrawVerticesUP `819C90D8`, SetTexture `819C8C60`, SetVS `819C6BE8`, SetPS `819C69D0`, Resolve `819CA3E0`, soumission `819CC490` (`VdSetSystemCommandBuffer`), image `818A1368`←`818A1B58`←`818A2500`.
- ✗ PM4 : `src_xam_d3d/xam_d3d_hooks.cpp` (+`xam_d3d_entries.inc` 1347 adresses `819B0000-819F0000`) `sub_` forts → `hudd3d_call` → `native_gpu/src/hud_front.cpp` (2e `ngpu_core`). Cible effacée avant image ; soumission ≤60 Hz.
- 852x480 → `ngpu::HudComposite` sur 1280x720 alpha prémultiplié. `HudActive()` (16 px alpha≥8) suspend entrées Dashboard jusqu'au relâchement.
- Fond atténué : 1er dessin (quad plein, vs `509E…` ps `4D19…`, `ColorFactor` .22) sauté, facteur appliqué au Dashboard dans la bbox (? vs console).
- `VdRegisterXamGraphicsNotification`/`VdCallGraphicsNotificationRoutines` (`kernel_video.cpp`) : rappel `818A04F8` msg 2 (`X_DISPLAY_INFO`) puis 1, sinon sommets NaN. `VdQuerySystemCommandBuffer`=1.
- Overlay D1OVL (reg `1860-186B`, PM4 type0 dans tampon système) : toasts 244x90 bas-centre, sans entrées.
- Indicateur du geste Kinect Guide (bras gauche à 45°) : même plan, surface 360x361 fenêtre (0,304)-(360,665), plan activé ~2 s. ⚠ Même adresse physique que le HUD 852x480 (`1F488000`) ; plan désactivé + surface de la taille de la fenêtre → ni composition plein écran ni `HudActive()` (`OverlayPlaneHidden`, `hud_front.cpp`) ; avant 4/12 : anneau étiré ×3,6/×2 sur tout l'écran.
- Shaders `tools/hud_shaders.py extract|translate` : 34 conteneurs `102A0E0x` (29 PS 5 VS), 34/34 traduits (mesuré 2/12) ; nom = XXH3-64 microcode vfetch à 0 ; `DASH_HUD_SHADERS`.
- HUD tourne dès image 2 (chrome de chargement sans demande ; `DASH_HUD_CHROME=1`).
- XAM embarque D3D9 2.0.2099.16 et XUIRNDR 13604 ; `hud.xex` sans D3D. Image `818A1368` : boucle libre ~2400/s sans vsync ; `XuiRender` `8186F398` ; descripteur de `VdSetSystemCommandBuffer` = adresse PHYSIQUE ; périphérique HUD `40870700`. Tuner : 9 conteneurs `102A0E0x` ajoutés à la partie hud de l'import.

## Entrées (palier H, `common/src/kernel_xinputd.cpp`)

- XAM : `DrvSetUserBindingCallback(818AD898)` ; fil hôte appelle (handle, id=`10000001+N`, type 0, retrait, &port), N=slot `InputSystem` (clavier MnK=user 0). Slot 0 annoncé au boot ; 1-3 à la connexion (poll 250 ms, port=slot), retrait r6=1 après 1 s. Port par handle `818AD508`, table `81BFD948` (`+8+8*(7*port+type)`). `XInputdReadState(id)`=`GetState(id-10000001)`.
- `src_xam_patch/xam_input_patch.cpp` sur `818C4240` : (1) manette virtuelle si XAM répond `48F` + flag `80000000`, (2) fusion des autres (boutons OU, gâchettes max, sticks max ; `DASH_XAM_INPUT_MERGE=0`). Raison : UI HUD ne lit que le port de son user (`818C63E8`).
- Bouton Guide : `dash_input.h` active `guide_button` SDL (`DASH_GUIDE_BUTTON=0`) ; `dash_guide_front.cpp` lit users 0-3 → `XamShowGuideUI(user)`.
- Dashboard lit via HLE (`ANY_USER` 0-3) ; frappes HLE vidées quand HUD focus. Test `tools/xkeys.py` `XKEYS_HOLD=0.12`.
- Manettes virtuelles : `DASH_TEST_PAD_FIFO=<fifo>` + `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1` (`dash_test_pads.cpp`) : `attach 0`, `detach 1`, `1 down 1|0` (a b x y back guide start ls rs lb rb up down left right), `1 axis lx 20000`. Ordinal = ordre de branchement.
- Arrivée de manette : mot `81BE1E10`. `XGetVideoMode` = ordinal 977.

## Profil / stockage (palier N4)

- XAM écrit CON `Content\<XUID>\FFFE07D1\00010000\<XUID>` ; pilote STFS minimal `kernel_stfs.cpp`, volume = `<game_data_root>/profiles/<XUID>/` (autres `.stfs/`). `StfsControlDevice` : 0 début écriture, 1 fin, 2 vérif, 3 empreinte (36 o SHA-256), 4 validation, 5 état. Paquets lisibles par ce noyau seul.
- `Account` 24 o (`XDASHOBF`, len, CRC-32) + clair (`kernel_obfuscate.cpp`) ; HMAC-SHA-256 clé locale aléatoire `<état>/local_console.key` (`kernel_localkey.cpp`) ; XUID offline `0xE…` (`818AFAD0`). ✗ clé console fabriquée. Reset : supprimer `profiles/<XUID>` + `Content/<XUID>`.
- `dash_auto_profile`=false : sans profil gamertag vide, succès.
- Banc ✓ : « No Profiles Found » → createprofile + vk → `XamProfileCreate` → Logon → My Xbox ; redémarrage « 1 Profile Found ». Gamertag XMB : synchro HLE (`760dc82`). `DASH_TEST_SIGNIN`.

## Partition système étendue

- signin appelle MiniCreator si `XamPackageManagerGetFileSize` ≠0 ; index `system.manifest` (signé). `MountSystemExtPartition` : `<données>/SystemExtPartition` sur `\Device\HostSystemExtPartition` + lien (NullDevice masquerait) ; `XboxKrnlVersion` = Dashboard.
- `xenondash_import.py:build_system_ext` depuis `$SystemUpdate` (manifeste racine ; `FFFE07DF0000000{1,2,6,8}` → `Content/0000000000000000/FFFE07DF/00008000/` ; `Xna_TitleLauncher.xex` → `32000100/` ; reste → `20352400/`), atomique via `.new`. Réparer : `AppRun --system-ext-only`.

## Guide

G → `ShowXamGuide` → `XamShowGuideUI` (772, `81898630`) → portier `8189F0D0` → msg `20004117` app 254 (`8187B960`) → `8000000B/80000007` (req `402E9B80`, scène +4) → `8189BE20` (scène 21015) → `818A21B0("hud.xex")`. Portier refuse (5) si `81BFCAE8`≠0 → `ShowXamGuide` le met à 0 le temps de l'appel. Ouvreur exige `81BFCAE8`+172≠0, +176≠0, +216=0 ; posés par fil HUD (`818A2F90`→`818A2C98`) avec `XeKeysGetStatus=4`. Boîtes fermées au B. `DASH_HUD_DISABLE=1` : Guide accepté invisible.

## Médias

XMP → XAM : `MediaSourceSelection.xur` (`dashcommon.xzp`) envoie `0007002B` (HLE : `8007065B`, retour Welcome). Table `81893EE0` (`81C06F78-B8*id`), objet `81C07688`.

## Variables

| var | effet |
|---|---|
| `DASH_XAM_MODULE` | 2 module+entrée, 1 module |
| `DASH_PROFILE_MODE` | `xam` ; ⚠ inutile sans MODULE (capture « OK » = HLE) |
| `DASH_XAM_STATE`, `DASH_XAM_REDIRECT`, `DASH_XAM_NOREDIRECT` | |
| `DASH_XAM_SYNC`, `DASH_XAM_FIBER_FIX=0`, `DASH_XAM_INPUT_PATCH=0`, `DASH_XAM_GFXNOTIFY=0` | diagnostic (ancien comportement) |
| `DASH_XAM_EXPERIENCE_REDIRECT=1`, `DASH_XMP_HLE=1`, `DASH_VIDEO_DISCOVERY=0` | |
| `DASH_XEKEYS_STATUS=hex` | défaut 4 |
| `DASH_XAM_TRACE_MODULE=n`, `DASH_XAM_EXPORTS=ords`, `DASH_XAM_ALT=nom` | `[xamtrace]` ; adresses ; autre module |
| `DASH_HUD_SHADERS`, `DASH_NGPU_SHADERS` | |
| `DASH_HUD_NOTIFY=1` | `XN_SYS_UI` aux titres (off : bloque UI système) |
| `DASH_HUD_{DISABLE,NOIDLE,NODIM_SKIP,NODRAW,CHROME,MSGBOX_KEEP}`, `DASH_XAM_NO_BOOTBOX` | diag |
| `DASH_HUD_{RESOLVES,EVLOG,DUMP,STATS,DRAWRANGE,TEXDUMP,CALLERS,D3D_TRACE,D3D_SEQ,D3D_SEQT,D3D_DEVDUMP,D3D_PROBE}` | traces `hud_front.cpp`, `hud_d3d_trace.cpp` |
| `DASH_TRACE_VD{,_SCAN,_DUMP}` | tampon système |
| `DASH_GUIDE_TRACE`, `DASH_LOGON_TRACE` (`818B2BF8`), `DASH_WATCH_APPS` (`817E4B64`) | |
| `DASH_TEST_{MSGBOX,KEYBOARD,SIGNIN,CREATEPROFILE,GUIDE}=s`, `DASH_TEST_BUILDBOX=start\|fail\|progress` (`_WAIT`), `DASH_TEST_UI=s`+`DASH_TEST_UI_CALL="Import:a,b,w:txt;…"`, `DASH_TEST_PEEK=addr`, `DASH_TEST_NAV=s`+`DASH_TEST_NAV_PARAM=hex` (données de lancement XAM {+4 = param} + `0x80040016`), `DASH_TEST_XNOTIFY=s`+`_ID=hex`(défaut 6001A)+`_PARAM` (`XNotifyBroadcast` de XAM recompilé) | fenêtres sans manette |
| `DASH_RETURN_CHANNEL=0`, `DASH_AUDIO=nop`, `DASH_RETURNED_FROM`, `DASH_XENIA`, `DASH_AVATAR_EXE` | |
| `REX_LOG_THREADS`, `REX_LOG_DLLMAIN`, `REX_ALIAS_XEX_HEAPS` | runtime |

Repro : build puis `DASH_DISPLAY=92 DASH_RUNS=d DASH_ENV="…" ./run_headless.sh 40 essai` (`input_test.sh` touches ; `DASH_ROOT` ; `DASH_ARGS=--log_flush_interval=1` ; `DASH_GPU_ARG=` vide).

## ⚠ Pièges

- `/dev/shm` 64 Mo (conteneur) : arène 4,5 Go → SIGBUS ; runtime utilise `memfd_create`.
- Lire `ctx.lr/r3` à l'entrée ; adresses PPC via `lis/addi` (grep littéral inutile). Objets `0x40…` = vue physique (`TranslatePhysical`).
- gdb : `handle SIGSEGV nostop noprint pass` ; watchpoint alias hôte (`182000D64`, pas `192000D64`) ; ptrace interdit → SIGINT à gdb.
- Runtime périmé près de l'exe → « Enter Pass Code » (manque `d787e8fe`).
- `Partition1`/`game:` masquent la flash ; `GAME:`≠`game:`.
- `.xexp` = delta, inutilisable. Hooks `common/` liés à tous les Dashboards ; ceux XAM actifs seulement si appelant dans XAM.
- `XeKeysVerifyRSASignature`=TRUE (SHA-1 contenu vérifié ; `8185A4C4`, `818BF0C0`). `XexLoadExecutable` (lr `818783AC`) lit nom vide : ✗ faire échouer avant correction ; `XexStartExecutable` (lr `8187A028`) sur fil système.
- XAM instance unique : ✗ état par titre/processus.

## Ouverts

- Option 2 sans B ; créer un profil au nom existant « a » → « must begin with a letter » (code erreur « nom pris » ? non mesuré).
- `ReadProfileSettings` via XAM : gamertag+avatar OK, image joueur disparaît (réglage `402C0011` absent du GPD ?).
- HUD : booléennes PS (`+2780/+2790` ?, `CopyAlpha 817E59F0/817E5B70` ?), gamma, MSAA, clip ; ~34 i/s lavapipe (`ReadResolved`+`WaitIdle`) → attendre vsync.
- Texte de boîte figé (`XuiTextElementSetText` ✗ essayé) ; toast recouvre « Masquer ».
- Bouton Achievements hub non relié (`kActionAchievements`, `dash_guide_actions.cpp`) ; déblocage par titre non testé.
- `\Device\CdRom0` réel, médias.
- ✓ 7/12 `XexModule::ReadImage` ne fait plus `BaseHeap::Reset` (vidait images, tables de fonctions et alias des modules déjà chargés ; recouvrements non détectés) ; alias déjà libérés par `DestroyFunctionTable`, image par `Unload`. Banc `--suite` OK, `[sys] clamping alignment base=92EA8000` ×2 inchangé. ? rechargement du même module sans `Unload` non mesuré (AllocFixed refuserait).
- signin/createprofile/gamerprofile simultanés impossible.

Docs anciennes : `git show edeedcf:docs/{xam_recompile,xam_13604_compilation,xam_etat,avatar_hub}.md`.
