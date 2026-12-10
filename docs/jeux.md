# Jeux : bibliothèque, recettes, recompilation à la demande

13604 : scan dossier → recompile natif au 1er lancement (cache) → lance (`ngpu_core`) → revient. ✗ émulation : non rendu = refus avec diagnostic. 0 fichier jeu/shader/généré au dépôt. Récit : `historique/jeux.md`.

## Parcours

AppImage → `~/XenonDash/Games` (`XENONDASH_GAMES_DIR`, `--games-dir`) → `game_library.py init`+`scan` au boot (>4 s en fond ; auto sous AppImage `XENONDASH_AUTOSCAN=1` ou `--dash_library_scan`) ; F6 rescan, F5 liste → tuiles My Xbox / Game Library → Play : sans cache, build détaché (`progress.json`, étape n/8), auto-lancement, retour relance `$APPIMAGE`. Refus (`supported=false`+`reason`) / échec (disque, toolchain) : message, imports → `E_FAIL`.

| fichier | rôle |
|---|---|
| `common/src/dash_launch.cpp` | registre, `LaunchGame`, `Resolve()`, `XamLoaderGetMediaInfoEx`, `BuildStatePath`/`ResumeBuild` |
| `dash_content.cpp` | énumérateur agrégé (512 o) |
| `dash_achievements.cpp` | `AllTitles()` + jeux bibliothèque |
| `dash_xam_hud_ui.cpp` | boîtes de construction (N5) |
| `tools/{xcontainer,game_library,recipe_build,gen_title_xam_imports}.py` | formats, inventaire, build, routage XAM mode titre |

Registre : `games.toml` (manuel, prioritaire) puis `games.auto.toml` (`--dash_library_toml`, `XENONDASH_LIBRARY_TOML`, défaut `${XDG_DATA_HOME:-~/.local/share}/xenondash/library/`), cache date+taille. Jamais lancés : ajoutés en mémoire à `FFFE07D1.gpd` (0 succès, icône `XamReadTile(Ex)` 1) ; dates `<profil>/library_played.txt` ; ✗ écriture GPD.

## « Play Game » hub 13604

- `XamLoaderGetMediaInfoEx` (stub → hub abandonnait ; `92236178 922447F8 92244748 923133E0`) : out a=type média (1 disque jeu, 0 aucun), b=TitleID, c=0 ; ret 0 (déduit ; c=-2 → « aucun jeu »).
- Play → `XamLoaderLaunchTitleEx(NULL,12)` = « disque » → `Resolve()` → `LaunchGame`.
- Game Library : requiert record de titre créé par `CLoaderTask` pour éléments `XamContentAggregateCreateEnumerator` type {4000,5000,7000,80000,D0000}, bits0-1 de +506 nuls ; lit 512 o (zéro-remplir). Tout = D0000 (7000 ôtait icônes Skate, cause ?).
- Hub reste noir après LaunchTitle → relance Dashboard immédiate, état `~/.local/share/xenondash/current_build.json` (pid, cache | refus 1×) ; `ResumeBuild`. F5 : même processus.
- Natif : ✗ ImGui → boîte Xbox. `dash_auto_disc` supprimé.
- Méthode : gdb batch, breakpoint non bloquant sur 353 `__imp__X*` (`dash_init.cpp`), log r3..r6.
- Game Library = code natif (pas Lua) : `Arcade::CTitleSelectorScene` (`arcade.xzp`), code `92296000-922AF000` ; singleton `9297A4F0` (1264 o) ; `CLoaderTask` vtable `92024D3C`, créée seulement par `sub_922A4210`, états `sub_922A9F40` ; sources disque (`922A47D8`, source 4) et cache de contenu (`929705D8`) ; liste vide = tampon de pile non initialisé (`sub_92242C00`, sp+96) ; filtre `922ADBF8` : `E0000` seulement si TitleID `584E07D1`, type 2 seulement `584E07D1`/`D2` ; titres joués = décorent un enregistrement existant (+304), n'en créent pas.

## Formats (détection par contenu)

| fmt | reconnaissance |
|---|---|
| `dir` | `default.xex` (casse libre) |
| `xex` | `XEX2` (données à côté) |
| `xdvdfs` | `MICROSOFT*XBOX*MEDIA` secteur 32 à 0, `0FD90000`(XGD2), `02080000`(XGD3), `18300000`(XGD1), `FB20`, `20600`(OG) ; lecture ciblée |
| `stfs` | `LIVE/PIRS/CON ` + descripteur |
| `god` | `LIVE/PIRS` SVOD (octet `3A9`=1) + `.data/Data0000…` → XDVDFS reconstruit |
| `tree` | `<TitleID>/<type>/<paquet>`, récursif |

STFS : hash tous les 170 blocs (L0), 28 900, 4 913 000 ; 1 bloc/table LIVE/PIRS (bit0 `37B`), 2 CON ; refuse chemins absolus/`..`. SVOD : `DataNNNN` = 1 hash maître + 203×(1+204 blocs 4096) ; volume secteur 32, offsets 2000, 1000, puis liste ISO.
Identité : XEX2 (TitleID, MediaID, version) ; nom/icône XDBF `0x8000` via `rexglue dump-xex` (`XD_REXGLUE`) | `xexinfo` (`XD_XEXINFO`) | en-tête STFS/GOD | `Titre <ID>`.

```
xcontainer.py info <p> [--fast] | list <p> [--json] | cat <p> <f> | extract <p> <dst>   # marqueur .extracted.ok
game_library.py init [--dir] | scan [--dir --out --force --json] | list [--out --json]
```
Scan : → `library/` ; profondeur 8, liens suivis, cachés ignorés ; 1 jeu/TitleID (version max puis dir,xex,xdvdfs/god,stfs ; reste `alternates`) ; `not_games` (saves, DLC, profils, thèmes, MAJ `B0000`/`default.xexp`, `default.xbe`, module, `FFFExxxx`) ; `errors`/`unrecognized` non fatals ; cache (chemin,taille,mtime) 144 sources 1,3 s / 0,14 s. Sorties `games.auto.toml`, `library.json` (schema 1 : games, not_games, errors, unrecognized, sources), `icons/<ID>.png` (`icon_oversize` >16 Ko), `icons/.cache/`.
```toml
library = true
[game.45410813]
name = "skate."
recipe = "/abs/source"      # dir, default.xex, ISO, STFS, en-tête GOD
type = "arcade"             # arcade | demo(80000) | xna(E0000)
icon = "/abs/icons/45410813.png"   # + format, media_id, version (info)
```
Limites : ISO/GOD/CON validés sur synthétiques seulement (LIVE/PIRS : 1 réel) ; SVOD 2000 non vérifié ; ✗ déchiffrement, multi-disque, `.iso.0`, lancement Xbox OG.

## Recettes (`games/<ID>/`) + `recipe_build.py`

Skate `games/45410813/` : `recipe.toml` (schema 1 : `[[xex]] version, media_id, sha256_image`=VERROU ; `[codegen] [shaders] [render] mode="native" [build] min_ram_gb,min_disk_gb,arch_flags,estimate_minutes [bootstrap]`), `functions.toml`, `runtime.toml`, `d3d_profile.toml` (`[device][functions][constants][null_gpu][profile][runtime]` → `d3d_profile.generated.h`, `d3d_hooks.generated.inc`, 1 `REX_HOOK_RAW`/`[[hook]]`), `src/`, `native/{front,null_gpu}.cpp`, `tools/` (shaders des `.big`).

`recipe_build.py identify|build|status|launch-info|clean <src> [--generic]` (build `--force --stages --jobs`).
Étapes : identify → prepare → extract → scaffold (`templates/game/`) → codegen → shaders (`shader_cache.cpp`) → compile (`-march=x86-64-v2`, j=min(cœurs, RAM/2,2 Go)) → bootstrap (Xvfb+lavapipe). ✗ `--container`.
Cache `$XDG_DATA_HOME/xenondash/games/<ID>/<clé>/{project,shaders,bin,build.ok,progress.json,*.log,stamps}` ; clé = SHA-256(image XEX, schema, empreinte codegen, XenosRecomp, `[codegen]`+fichiers). Hooks/façade → ✗ re-codegen.
Skate ref : clé `d86199b86b4ee9d2`, image `5b7c7cf4a9c2dafe55b13aaa1d91b5930aafbb94b5effc852ed8ac3f84196fb9` (0.0.0.3, `21D6D331`), 348 shaders (`shader_cache.cpp` `06880cfb8e8c044d1bab59f16db8544f35a0b1f786d0b7edcbab4e2f89e59553` = Skate1Native), cache ~600 Mo, froid 12 min (codegen 124 s, shaders 197, compile 357, boot 43), 20-70 s après hooks, RAM 5,8 Go, 40-50 i/s lavapipe.
Façade Skate (port de Skate1Native `81805f51`) : `native_gpu::Core`, `StaticShaderProvider`, D3D rendu au Swap par fil, `native_gpu_aspect/render_scale`, présentation `vk_backend`.

GPU nul (`null_gpu.cpp`) : publie `*(dev+10896)`=`dev+10908` + vblank 60 Hz.

| | 6770 | Skate (XDK 5632) |
|---|---|---|
| WaitFence | `9212A418` | `82CB11C0` |
| WaitDrain (+60) | `92129788` | `82CB0060` |
| WaitSecond (+4) | `921296F0` | `82CAFF88` |
| Vblank | `92121210` | `82CCB758` |

Mêmes `+10896/+10908` ; au-delà ≠ (14884/14876) → table par jeu.

## Générique (sans recette)

Recette si XEX verrouillé, sinon `games/_generic/` (`--generic`, `XD_GENERIC=1` ; `XD_MIN_DISK_GB`). scaffold (`d3d_match.py` → `gen/`), codegen (`codegen_loop.py`), shaders (`_generic/tools/scan_shaders.py`), compile (stubs imports inconnus), bootstrap. `identify` : `mode supported reason xdk static_libraries d3d{found,missing,weak,offsets,layout,optional_missing,offset_sources} extra_modules generic_supported/reason`.

**d3d_match** `match|analyze <xex|image> [--exclude F] | compare <xex> <profile> | learn` :
- jetons PPC lâches/serrés ; signatures `tools/d3d_signatures/*.json` ← `references.toml` (jetons, consts, imports, champs device, relations `after_end/after/callee_of`) ; candidats 5-grammes sur `.pdata` + 14 jetons ; score moyen, contrôles (`VdSwap`), unicité, marge.
- REQUIRED (11) : DrawVertices DrawIndexedVertices Clear Resolve Swap CreateVS/PS VblankHandler WaitFence WaitDrain WaitSecond. OPTIONAL : Begin/EndVertices BeginTiling GpuBeginShaderConstantF4. Offsets : vertex_shader pixel_shader index_buffer fence_ptr fence_value drain_ptr_word second_word fetch_* reg_surface_info reg_copy_dest_base.
- `D3DDevice` capturé à l'exécution (r3 1er hook, validé 2×).
- supported = 11 requis ≥0,85 + offsets VS/PS/index+4 GPU nul. Layout → `ngpu_core/src/device_layout.h` (canonisé). Famille `experimental` (aucune aujourd’hui) : refus sauf `XD_ALLOW_UNSUPPORTED=1`. ✗ baisser le seuil.
- Familles : `skate-5632` `dash-6770`(6132) `dash-13604` `kinect-4802` `kinect-11775` `crt-13604` `crt-17559` (setjmp). Familles 21256 (D3D, fibres) retirées 2/12 : adresses reprises de Trials ReVolution (sans licence).

**Façade** `_generic/native/{front,null_gpu}.cpp`, `src/` GenericApp ; pilotée par `gen/*.generated.*`. Vs Skate : ✗ image élargie/liste UI, échelle 1, Swap généré, `Layout()`. Shader absent : log, dessin sauté, microcode écrit.

**Codegen** : branches non résolues, fn par pointeur (`find_ptr_funcs.py`+`filter_inside.py`), funclets, hooks, setjmp/longjmp (thunk `b setjmp` résolu à l'appel : `ppc_setjmp` dans le cadre de l'appelant), `dcbz` = 128 o comme `dcbz128`, `REX_STUB_RETURN`. `func_discover.py` hors `.pdata` : `data`, `code` (bruité 70/1045, filtré), `data-in` ; ⚠ jamais un thunk d'import (`img.thunks`) : Skate plantait (13 thunks ex `8305822C`, récursion `82E5B328/468`). Off par défaut : `XD_CODEGEN_BISECT=1` (`max_iter` 14), `XD_BOOT_COLLECT=1`, `XD_BOOT_LOOPS`(12). `failure.json`.
Limite : fn par pointeur invisibles → « Call to invalid or unregistered function » → `games/<ID>/missing_functions.toml` (cache user), rebuild (~3 min/adresse). Ex Skate sans liste : `82BEB578`.
**Shaders** : conteneurs `102A11xx` (en-tête 24) dans fichiers+image ; ✗ décompression RefPack/zlib. Manquant : `not in the shader cache … draw skipped` + `missing_shaders/*.bin` → rebuild. Cache dépend de rév. `d3d_match`, signatures, `codegen_loop`.

| XEX | XDK D3D9 | rôles ≥0,85 | vs/ib/fence | verdict |
|---|---|---|---|---|
| Skate | 5632 | 16/16 | 12688/12428/10896 | ✓ |
| Dash 6770 | 6132.4 | 15/16 (BeginTiling .77) | idem | refus (façade propre) |
| Kinect Adventures! 4D5308ED | 11775.3 | 16/16 | 12872/12612/10896 | ✓ |
| Dash 13604 | 20158 | 11/11 requis (2/12 ; aussi sans famille `dash-13604`) | 12872/12612/10896 | ✓ matcher (façade propre) |
| Dash 17559 | 17559 | 5/16 | 13072/12812/11024 | refus |
| Trials Fusion | 21256 | 3/16 | idem 17559 | refus |

Adresses : 6770 (14/14) Begin/End `925CC6B8/925CCB58`, CreateVS/PS `9212EE10/9212ED00`, SetVS/PS `9212E7E8/9212E4E8`, SetTexture `92123F20`, Set{V,P}ConstF `9212E2D8/9212E3C0`, Swap `92121950` (public `92121EE8`, `front6770`), Vblank `92121210`, waits `9212A418/92129788/921296F0`. setjmp/longjmp : 13604 `9288D320/9288CEF0`, 17559 `9291C760/9291C330`, Trials `82BC4F60/82BC5520`. Skate Swap `82CCBE98`, Create wrappers `82CC1078/82CC0EE8`, ctors `82CC1038/82CC0EB0`. XDK tardives : scores .7-.97 non fiables.
Skate générique : 115 154 fn (10 476 par ptr), 177 shaders (recette 348), device `40002200`, 1280x720, ~17 min.

**Kinect Adventures!** : générique ✓ intro, « espace de jeu », copyright en mode titre (XAM dans le processus ; `XD_XAM`). Menu attend joueur suivi (réel|rejeu `rec4`). Ouvert : textes superposés, 2 shaders NUI refusés DXC. ⚠ `Resolve` interne, audio cadencé, runtime à jour.

**Trials Fusion XBLA** : refus (mesures ci-après avec la famille 21256, retirée) (13 rôles <.85, ombre ≠ : vs 13072, ib 12812, `vertex_constants_slot` -304). `XD_ALLOW_UNSUPPORTED=1` : 58 674 fn, compile, device `40852680`, 1024x608 NOIRE (`draw without a bound shader in the device shadow`) ; piste `GpuLoadShaders` ?. Manque : refs 20158/21256, ombre paramétrable, fibres XAPI, 61/253 fn par ptr, `UplayBrowser.xex`, Bink, DLC ; Dashboard n'affiche pas `reason`.
- `.pdata` : paires (début, `>>8 & 0x3FFFFF` = nb d'instructions), déjà exploitée en entier par rexglue ; `.reloc` absent de l'image décodée ; Skate pur : 44 entrées absentes (32 bases de `switch`, 8 `{end, parent}`). ⚠ Adresses Trials non reprises (licence).

## AppImage / e2e

AppImage 49,9 Mo à la mesure avant toolchain (19,8 `--no-build-tools`) ; actuelle → `technique.md`. `usr/share/xenondash/` : `tools/*.py d3d_signatures templates xexinfo games/ ngpu_core native_gpu common cmake`, `out/runtime/stage`, XenosRecomp (+`shader_common.h` sinon SIGSEGV), `libdxcompiler/libdxil` ; `TOOLS_DIRS/ROOT_DIRS`. AppRun : lien `~/.local/share/xenondash/runtime-<v>` = `XENONDASH_ROOT` (chemins stables), `XD_XENOSRECOMP`. Hôte hors toolchain embarquée : python ≥3.11, clang, cmake, ninja, 40 Go.
- `dashboards/2.0.13604.0/e2e_jeux.sh` : Xvfb :94, HOME temp, `taskset` 6 ; `E2E_{GAME (requis),OUT,HOME,DISPLAY,CACHE_FROM,CORES}`. HOME sur disque (tmpfs 16 Go refusé).
- `unittest -p 'test_library_*.py'` (`XD_TEST_TMP`).
- Réf Skate : scan 2 s, froid 25 min sous charge, natif, retour, 0 FATAL.

## Reste

Trials ; Dash 17559 générique (✗ Swap) ; 13604 : verdict générique ✓, build générique non essayé ; « fonction non enregistrée » non fatal (tout collecter) ; flot `lis/addi` ; RefPack/zlib ; cache pipelines ; codegen incrémental ; Skate en générique ; recettes Trials ; `--container` ; ISO/GOD/STFS e2e non vérifiés ; tuile My Xbox/« All Games » ; options AppImage non rejouées à la relance ; Skate : copie CPU 720p, gamma 1,16 approx, MSAA, `.sk1c`.

Docs anciennes : `git show edeedcf:docs/{nxe_jeux,recompilateur_generique,recettes,bibliotheque}.md`.
