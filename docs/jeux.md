# Jeux : bibliothèque, recettes, recompilation à la demande

Le Dashboard Kinect 2.0.13604 reconnaît les jeux d'un dossier, les recompile en natif au premier lancement (cache), les lance avec le rendu natif `ngpu_core`, puis revient au Dashboard.
Zéro émulation (ni plugin GPU `xenos`, ni Xenia) : un jeu que le mode générique ne sait pas rendre est refusé avec un diagnostic, jamais basculé sur l'émulation.
Le dépôt ne contient aucun fichier de jeu ou de Microsoft, shader, code généré ou binaire : seulement du code, des adresses, des paramètres et des masques de signatures.
Licences : code de Skate repris de Skate1Native (GPL-3.0) ; voir `ngpu_core/THIRD_PARTY.md`.

## 1. Parcours utilisateur

1. Lancer `out/appimage/XenonDash-Kinect.AppImage`. `AppRun` crée le dossier de jeux `~/XenonDash/Games` (ou `$XENONDASH_GAMES_DIR`) et l'annonce ; `AppRun --games-dir` l'affiche.
2. Y déposer ISO, dossiers extraits (avec `default.xex`), paquets XBLA (STFS), GOD, liens symboliques.
3. À chaque démarrage : `game_library.py init` puis `scan` (cache incrémental ; au-delà de 4 s le scan continue en arrière-plan). **F6** relance un scan, **F5** ouvre la liste des jeux
   (A lance). Le scan au démarrage n'est actif que sous AppImage (`XENONDASH_AUTOSCAN=1`, posé par `AppRun`) ou avec `--dash_library_scan`.
4. Le jeu apparaît dans My Xbox (« Play <jeu> », « Latest Games ») et Game Library > Recent Games, avec nom et icône.
5. A sur la tuile, ou Game Library > <jeu> > Play Game, ou Y dans Recent Games : sans binaire en cache, recompilation en processus détaché suivie par `progress.json`
   (étape *n / 8*) ; à la fin le jeu se lance seul, et au retour `$APPIMAGE` est relancé.
6. Refus (`supported=false` + `reason` de `recipe_build.py launch-info`) ou échec (espace disque, `clang`/`cmake`/`ninja` absents) : message, Dashboard utilisable, les imports de lancement renvoient `E_FAIL`.

| Fichier | Rôle |
|---|---|
| `common/src/dash_launch.cpp` | registre fusionné, `LaunchGame`, `Resolve()`, `XamLoaderGetMediaInfoEx`, suivi de construction (`BuildStatePath`, `ResumeBuild`) |
| `common/src/dash_content.cpp` | énumérateur de contenu agrégé (éléments de 512 octets) |
| `common/src/dash_achievements.cpp` | `AllTitles()` : jeux de la bibliothèque ajoutés à la liste des jeux joués |
| `common/src/dash_xam_hud_ui.cpp` | boîte de message Xbox (démarrage et échec de construction), palier N5 de `docs/xam_recompile.md` |
| `tools/xcontainer.py`, `game_library.py`, `recipe_build.py` | formats, inventaire, moteur de recompilation |

Registre : `Games()` charge `<game_data_root>/games.toml` (manuel, **prioritaire** : un TitleID déjà vu n'est pas écrasé) puis `games.auto.toml` (`--dash_library_toml`, `$XENONDASH_LIBRARY_TOML`,
défaut `${XDG_DATA_HOME:-~/.local/share}/xenondash/library/games.auto.toml`), mis en cache par date et taille. Jeux jamais lancés : `AllTitles()` ajoute en mémoire ceux absents de `FFFE07D1.gpd`
(0 succès, icône via `XamReadTile(Ex)` type 1) ; dernière date de lancement dans `<profil>/library_played.txt` (`TitleID FILETIME`). Rien n'est écrit dans les GPD.

## 2. « Play Game » dans le hub 13604

- **Cause racine (corrigée)** : `XamLoaderGetMediaInfoEx` était un stub du runtime. Le hub l'appelle (`sub_92236178`, `sub_922447F8`, `sub_92244748`, `sub_923133E0`) avec trois sorties avant toute action
  et abandonne en silence sur des valeurs de pile aléatoires (il compare la 3e à 0 et à -2). Correctif dans `dash_launch.cpp` : a = type de média (1 = disque de jeu, 0 sans disque), b = TitleID, c = 0 ;
  retour 0. Sémantique déduite des comparaisons du hub, non documentée ; -2 faisait afficher « aucun jeu ».
- A sur « Play Skate » ou Play Game appelle `XamLoaderLaunchTitleEx(NULL, 0x12)` (NULL = « lancer le disque ») que `Resolve()` associe au jeu -> `LaunchGame`. Les trois imports de lancement renvoient `E_FAIL` s'ils reviennent.
- **Liste Game Library** : le hub ne liste un jeu que s'il a un enregistrement de titre, créé par `CLoaderTask` pour chaque élément de `XamContentAggregateCreateEnumerator` dont le type est accepté
  (0x4000, 0x5000, 0x7000, 0x80000, 0xD0000) et dont les bits 0 et 1 du mot à +506 sont nuls. Il lit 512 octets par élément (l'ancien énumérateur n'en écrivait que 0x150) : `dash_content.cpp` les remplit à zéro.
  Tous les jeux restent « Arcade Game » (0xD0000) : le type 0x7000 faisait disparaître les icônes de Skate, cause non établie.
- **Relance du Dashboard** : le hub prend `XamLoaderLaunchTitle*` pour un lancement réel et reste noir pendant la construction, quel que soit le retour du hook. Pour un appel du hub, `LaunchGame` relance donc le Dashboard
  tout de suite et passe l'état par `~/.local/share/xenondash/current_build.json` (pid, cache, ou refus à afficher une fois) ; la nouvelle instance reprend le suivi (`ResumeBuild`) et lance le jeu. F5 garde le suivi dans le même processus.
- Avec le rendu natif, les fenêtres ImGui (progression, F5, bibliothèque) ne sont plus dessinées : remplacées par la boîte de message Xbox. La simulation de disque (`dash_auto_disc`) est supprimée.
- Investigation : gdb en lot, point d'arrêt non bloquant sur les 353 imports `__imp__X*` de `dash.xex` (`dash_init.cpp`), journal de `r3..r6`.

## 3. Bibliothèque : formats (reconnus par le contenu, pas par l'extension)

| Format | Reconnaissance | Remarques |
|---|---|---|
| `dir` | dossier contenant `default.xex` (casse libre) | rien à extraire |
| `xex` | magie `XEX2` | rien à extraire ; le dossier doit contenir les données |
| `xdvdfs` | `MICROSOFT*XBOX*MEDIA` au secteur 32 aux décalages 0, `0x0FD90000` (XGD2), `0x02080000` (XGD3), `0x18300000` (XGD1), puis `0xFB20`, `0x20600` (Xbox d'origine) | lecture ciblée, jamais d'ISO lue en entier |
| `stfs` | magie `LIVE`, `PIRS` ou `CON ` + descripteur STFS | XBLA, démos, mises à jour, DLC |
| `god` | en-tête `LIVE`/`PIRS` à descripteur SVOD (octet `0x3A9` = 1) + `<en-tête>.data/Data0000...` | flux XDVDFS reconstruit sans les blocs de hachage |
| `tree` | dossier sans `default.xex` contenant des paquets (`<TitleID>/<type>/<paquet>`) | récursif |

STFS : table de hachage tous les 170 blocs (L0), 28 900 (L1), 4 913 000 (L2) ; 1 bloc par table pour LIVE/PIRS (bit 0 de `0x37B`), 2 pour CON ; extraction refuse chemins absolus et `..`.
SVOD : partie `DataNNNN` = 1 bloc de hachage maître + 203 sous-parties de (1 + 204 blocs de 4096 octets) ; volume XDVDFS au secteur 32 du flux reconstruit, décalages `0x2000`, `0x1000`, puis la liste ISO.
Identité : en-tête XEX2 (TitleID, MediaID, version) ; nom et icône : ressource XDBF du XEX (chaîne et image `0x8000`), image décodée par `rexglue dump-xex` (runtime construit, `out/runtime/stage/bin/rexglue`, ou `$XD_REXGLUE`),
à défaut `tools/xexinfo/build/xexinfo` (`$XD_XEXINFO`), à défaut en-tête STFS/GOD, sinon `Titre <TitleID>` sans icône.

```
xcontainer.py info <chemin> [--fast] | list <chemin> [--json] | cat <chemin> <fichier> | extract <chemin> <dest>   (extract idempotente : marqueur .extracted.ok)
game_library.py init [--dir D]   dossier (défaut $XENONDASH_GAMES_DIR, sinon ~/XenonDash/Games) + LISEZMOI.txt
game_library.py scan [--dir D] [--out O] [--force] [--json]   |   list [--out O] [--json]
```

Scan : sortie dans `${XDG_DATA_HOME:-~/.local/share}/xenondash/library/` (ou `--out`) ; récursif, profondeur 8, liens suivis, fichiers cachés ignorés. **Un jeu = un TitleID** : version la plus haute, puis format
(`dir`, `xex`, `xdvdfs`/`god`, `stfs`) ; les autres sources vont dans `alternates`. Hors jeux (`not_games`) : sauvegardes, DLC, profils, thèmes, mises à jour (`0xB0000`, `default.xexp`), Xbox d'origine
(`default.xbe`), module XEX, TitleID `FFFExxxx`. Illisible -> `errors`, non reconnu -> `unrecognized`, sans échec du scan. Cache par signature (chemin, taille, mtime) : 144 sources en 1,3 s à froid, 0,14 s en cache.
Produits : `games.auto.toml` (format de `games.toml`, voir `games.example.toml`), `library.json` (`schema` 1, `games`, `not_games`, `errors`, `unrecognized`, `sources` = cache),
`icons/<TitleID>.png` (copie telle quelle, `icon_oversize` au-delà de 16 Ko), `icons/.cache/`.

```toml
library = true
[game.45410813]
name = "skate."
recipe = "/chemin/absolu/source"   # dossier, default.xex, ISO, STFS ou en-tête GOD (recipe_build.py appelle xcontainer.py extract)
type = "arcade"                    # arcade (défaut), demo (0x80000), xna (0xE0000)
icon = "/chemin/absolu/icons/45410813.png"   # + format, media_id, version : informatifs
```

Limites : ISO, GOD et STFS CON validés seulement sur fichiers synthétiques (STFS LIVE/PIRS sur un paquet réel) ; décalage SVOD `0x2000` non vérifié ; pas de déchiffrement, de multi-disques
(autres disques dans `alternates`) ni d'ISO fragmentées (`.iso.0`) ; Xbox d'origine signalées, non lancées.

## 4. Recettes `games/<TitleID>/` et moteur `tools/recipe_build.py`

Exemple, Skate (`games/45410813/`) : `recipe.toml` (identité, verrou XEX, build, amorçage), `functions.toml` (bornes de fonctions, setjmp/longjmp), `runtime.toml` (réglages d'exécution),
`d3d_profile.toml` (périphérique, adresses D3D, shaders d'interface, GPU nul, constantes), `src/` (hooks propres repris de Skate1Native), `native/` (façade `front.cpp`, `null_gpu.cpp`), `tools/` (récolte des shaders des archives `.big`).
`recipe.toml` (schéma 1) : `[[xex]]` `version`, `media_id`, `sha256_image` (**verrou** : seul un XEX dont l'image décodée a ce hachage est recompilé) ; `[codegen]`, `[shaders]`, `[render] mode = "native"`,
`[build]` (`min_ram_gb`, `min_disk_gb`, `arch_flags`, `estimate_minutes`), `[bootstrap]`. `d3d_profile.toml` (`[device]`, `[functions]`, `[constants]`, `[null_gpu]`, `[profile]`, `[runtime]`) devient
`d3d_profile.generated.h` et `d3d_hooks.generated.inc` (un `REX_HOOK_RAW` par `[[hook]]`).

```
tools/recipe_build.py identify|build|status|launch-info|clean <source> [--generic]    (build : --force, --stages a,b, --jobs N)
```

Étapes : `identify` (XEX, `rexglue dump-xex`, SHA-256, verrou) -> `prepare` (disque, RAM, outils) -> `extract` -> `scaffold` (gabarit `tools/templates/game/`) -> `codegen` (`rexglue codegen`) -> `shaders` (récolte + XenosRecomp,
`shader_cache.cpp`) -> `compile` (cmake + ninja, clang hôte, `-march=x86-64-v2`, tâches = min(cœurs, RAM / 2,2 Go)) -> `bootstrap` (Xvfb + lavapipe : noyau et première image native). `--container` non implémenté.
Cache : `$XDG_DATA_HOME/xenondash/games/<TitleID>/<clé>/` (`project/`, `shaders/`, `bin/`, `build.ok`, `progress.json`, journaux `*.log`, `stamps/`) ; clé = SHA-256 de (image XEX, schéma, empreinte « codegen » du runtime, XenosRecomp,
`[codegen]` + fichiers de codegen). Changer hooks ou façade ne refait ni codegen ni shaders. `recipe_build.py clean <TitleID>` libère tout.
Skate : clé `d86199b86b4ee9d2`, image décodée `5b7c7cf4a9c2dafe55b13aaa1d91b5930aafbb94b5effc852ed8ac3f84196fb9` (version 0.0.0.3, MediaID `21D6D331`), 348 shaders, `shader_cache.cpp`
`06880cfb8e8c044d1bab59f16db8544f35a0b1f786d0b7edcbab4e2f89e59553` (identique à Skate1Native) ; cache ≈ 600 Mo, build à froid 12 min sans charge (codegen 124 s, shaders 197 s, compilation 357 s, amorçage 43 s),
20 à 70 s après un changement de hooks, pic RAM ≈ 5,8 Go, 40 à 50 images/s sous lavapipe.

Rendu : `native/front.cpp` porte la façade de Skate1Native (commit `81805f51`) sur `native_gpu::Core` (registre de shaders par clé de microcode XXH3, `StaticShaderProvider`, appels D3D rendus au `Swap` par un fil à part,
`native_gpu_aspect`, `native_gpu_render_scale`), sans plugin GPU, présentation par `native_gpu/src/vk_backend.cpp`.
**GPU nul** (`native_gpu/src/null_gpu.cpp`) : un fil publie « tout consommé » (`*(dev+10896)` = valeur `dev+10908`), un fil de vblank appelle le gestionnaire à 60 Hz. Même code dans les D3D de Skate (XDK 5632) et du 6770 :

| Rôle | Dashboard 6770 | Skate |
|---|---|---|
| attente de fence | `9212A418` | `82CB11C0` |
| drainage de l'anneau (+60) | `92129788` | `82CB0060` |
| fence secondaire (+4) | `921296F0` | `82CAFF88` |
| gestionnaire de vblank | `92121210` | `82CCB758` |

Décalages `+10896`/`+10908` identiques ; plus loin ils diffèrent (14884 contre 14876), d'où la table par jeu.

## 5. Recompilateur générique (XEX sans recette)

`build` prend la recette si `games/<TitleID>/` verrouille ce XEX, sinon le mode générique (`games/_generic/` ; `--generic` ou `XD_GENERIC=1` ignore la recette ; `XD_MIN_DISK_GB` abaisse le seuil d'espace).
`scaffold` (`tools/d3d_match.py` -> profil et crochets dans `gen/`), `codegen` (`tools/codegen_loop.py`), `shaders` (`games/_generic/tools/scan_shaders.py`), `compile` (stubs pour les imports du noyau inconnus), `bootstrap`.
`identify` renvoie `mode` (`recipe`|`generic`), `supported`, `reason`, `xdk`, `static_libraries`, `d3d` (`found`, `missing`, `weak`, `offsets`, `layout`, `optional_missing`, `offset_sources`), `extra_modules`, `generic_supported`/`generic_reason`.

**`d3d_match.py`** (`match|analyze <xex|image.bin> [--exclude FAMILLE]`, `compare <xex> <d3d_profile.toml>`, `learn`) retrouve les fonctions D3D de la XDK liées statiquement :
- jetons PowerPC lâches (classe d'opcode) et serrés (+ registres) ; signatures `tools/d3d_signatures/*.json` apprises depuis `references.toml` (jetons, constantes, imports du noyau, **champs** = décalages du périphérique lus
  à travers l'alignement, **relations** `after_end`/`after`/`callee_of`) ; candidats par 5-grammes sur `.pdata` + 14 premiers jetons ; score = moyenne lâche/serré, contrôles croisés (`VdSwap` pour Swap), unicité, marge sur le 2e candidat ;
- rôles requis (`REQUIRED_ROLES`, 11) : DrawVertices, DrawIndexedVertices, Clear, Resolve, Swap, CreateVertexShader/CreatePixelShader, VblankHandler, WaitFence, WaitDrain, WaitSecond ; facultatifs (`OPTIONAL_ROLES`) :
  BeginVertices, EndVertices, BeginTiling, GpuBeginShaderConstantF4 (absent de Skate) ; décalages lus : vertex_shader, pixel_shader, index_buffer, fence_ptr, fence_value, drain_ptr_word, second_word, fetch_*, reg_surface_info, reg_copy_dest_base ;
- l'adresse du `D3DDevice` n'est jamais figée : la façade la capture à l'exécution (r3 du premier appel crocheté, validé par deux appels) ;
- **verdict `supported`** : 11 rôles requis à confiance ≥ 0,85 et décalages `vertex_shader`, `pixel_shader`, `index_buffer` + 4 du GPU nul lus. La disposition de l'ombre est copiée dans `layout` et canonisée par `ngpu_core/src/device_layout.h`
  (`xenos_decode.h` ne lit que l'ombre canonique). Une famille `experimental` (`fusion-21256`) refuse le verdict sauf `XD_ALLOW_UNSUPPORTED=1` (diagnostic). Ne pas baisser le seuil pour faire passer un jeu ;
- familles : `skate-5632` (D3D 2.0.5632), `dash-6770` (2.0.6132), `crt-13604`, `crt-17559` (setjmp/longjmp), `xapi-21256` (fibres XAPI de Trials Fusion), `fusion-21256` (2.0.21256, expérimentale). Références : `games/45410813/d3d_profile.toml`,
  `native_gpu/src/front6770.cpp`, `dash_overrides.toml` 13604/17559.

**Façade générique** (`games/_generic/native/front.cpp`, `null_gpu.cpp`, `src/` = `GenericApp`) : pilotée par `gen/d3d_profile.generated.h`, `d3d_hooks.generated.inc`, `d3d_nullgpu_hooks.generated.inc`. Contre Skate : pas d'image élargie ni de
liste de shaders d'interface, échelle 1, Swap généré, disposition par profil (`Layout()`), `GpuBeginShaderConstantF4` seulement si le rôle est sûr. Shader absent du cache : journal, dessin sauté, microcode écrit.

**Codegen** (`codegen_loop.py`) : branchements non résolus, fonctions par pointeur (`find_ptr_funcs.py` + `filter_inside.py`), continuations de funclets, fonctions crochetées, `setjmp`/`longjmp` par signature, stubs `REX_STUB_RETURN`.
`tools/func_discover.py` ajoute les candidats hors `.pdata` : `data` (mot de donnée vers `.text`), `code` (`lis` + `addi|ori`, bruité : 70 vrais pour 1 045 faux, donc filtré), `data-in` ; **jamais un thunk d'import du XEX**
(`img.thunks`) : sinon Skate plantait (13 thunks dont `0x8305822C` devenaient des fonctions, `KeTlsSetValue` appelait un stub renvoyant 0, `sub_82E5B328` et `sub_82E5B468` se rappelaient sans fin).
Options, désactivées par défaut : `XD_CODEGEN_BISECT=1` (rejet par moitié, `max_iter` 14), `XD_BOOT_COLLECT=1` (toutes les adresses manquantes d'un coup), `XD_BOOT_LOOPS` (12). Rejets dans `failure.json`.
**Limite connue** : fonctions appelées par pointeur et invisibles de l'analyse statique. Le runtime s'arrête sur « Call to invalid or unregistered function » ; le bootstrap consigne l'adresse dans
`~/.local/share/xenondash/games/<TitleID>/missing_functions.toml` et demande de relancer (un codegen, ≈ 3 min, par adresse). Sans la liste de Skate1Native : `0x82BEB578`.
**Shaders** : `scan_shaders.py` balaie les fichiers du jeu et l'image (conteneurs Xenos, magie `0x102A11xx`, en-tête 0x24), archives non compressées comprises ; RefPack et zlib ne sont pas décompressés.
Un shader absent du cache est journalisé (`not in the shader cache … draw skipped`) et écrit dans `missing_shaders/*.bin` ; **reconstruire** (`build`) l'ajoute. Le cache dépend de la révision de `d3d_match.py`, des signatures et de `codegen_loop.py`.

XDK testées :

| XEX | XDK (D3D9) | rôles requis ≥ 0,85 | vertex_shader / index_buffer / fence_ptr | verdict |
|---|---|---|---|---|
| Skate | 2.0.5632 | 16/16 | 12688 / 12428 / 10896 | supporté |
| Dashboard 6770 | 2.0.6132.4 | 15/16 (BeginTiling 0,77) | 12688 / 12428 / 10896 | refusé (a sa façade) |
| Kinect Adventures! (4D5308ED) | 2.0.11775.3 | 16/16 (familles `kinect-4802`, `kinect-11775`) | 12872 / 12612 / 10896 | supporté |
| Dashboard 13604 | 2.0.20158 | 6/16 | 12872 / 12612 / 10896 | refusé |
| Dashboard 17559 | 2.0.17559 | 5/16 | 13072 / 12812 / 11024 | refusé |
| Trials Fusion | 2.0.21256 | 3/16 | 13072 / 12812 / 11024 | refusé |

Adresses retrouvées par le matcher : 6770 depuis Skate + CRT (14/14) : BeginVertices `925CC6B8`, EndVertices `925CCB58`, CreateVertex/PixelShader `9212EE10`/`9212ED00`, SetVertex/PixelShader `9212E7E8`/`9212E4E8`,
SetTexture `92123F20`, Set{Vertex,Pixel}ShaderConstantF `9212E2D8`/`9212E3C0`, Swap `92121950`, VblankHandler `92121210`, WaitFence/Drain/Second `9212A418`/`92129788`/`921296F0`. `setjmp`/`longjmp` : 13604 `9288D320`/`9288CEF0`,
17559 `9291C760`/`9291C330`, Trials Fusion `82BC4F60`/`82BC5520`. Skate : `Swap` `82CCBE98` (équivalent 6770 `92121950`, appelé par l'entrée publique `92121EE8` crochetée par `front6770.cpp`), enveloppes Create* `82CC1078`/`82CC0EE8`,
constructeurs `82CC1038`/`82CC0EB0`. Aux XDK tardives, les décalages ont bougé et les scores (0,7 à 0,97) ne sont pas fiables.
Skate générique pur : 115 154 fonctions (10 476 par pointeur), 177 shaders (la recette : 348, issus des archives RefPack), `D3DDevice captured at 40002200` (comme la recette), première image 1280x720, ≈ 17 min ; recette non régressée.

**Échec connu, Trials Fusion XBLA** (XDK 2.0.21256) : `supported` = false (13 rôles sous 0,85, ombre différente : vertex_shader 13072, index_buffer 12812, vertex_constants_slot -304). Avec `XD_ALLOW_UNSUPPORTED=1` : codegen 58 674 fonctions,
compilation OK, `D3DDevice captured at 40852680`, première image 1024x608 mais **image noire** (`draw without a bound shader in the device shadow … skipped`). Cause non établie ; piste : shaders chargés hors de
`SetVertexShader`/`SetPixelShader` (type `GpuLoadShaders`). Manquent aussi : références D3D 2.0.20158/21256, ombre paramétrable par profil, fibres XAPI à l'exécution, 61 fonctions par pointeur sur 253, XEX secondaire
`UplayBrowser.xex`, Bink, DLC. Sans le diagnostic la construction s'arrête sur le refus. Le Dashboard n'affiche pas encore le `reason`.

## 6. AppImage et test de bout en bout

`tools/make_appimage.sh 2.0.13604.0-xam` produit `out/appimage/XenonDash-Kinect.AppImage` (49,9 Mo ; 19,8 Mo avec `--no-build-tools`, sans recompilation de jeux). Embarqué sous `usr/share/xenondash/` : `tools/*.py`, `d3d_signatures/`, `templates/`,
`xexinfo`, `games/` (sans `tests/`), `ngpu_core/`, `native_gpu/`, `patches/`, `cmake/`, runtime précompilé (`out/runtime/stage`), XenosRecomp (avec `shader_common.h`, lu à l'exécution : sans lui SIGSEGV), `libdxcompiler.so`/`libdxil.so` ; listes `TOOLS_DIRS` / `ROOT_DIRS` extensibles.
`AppRun` crée le lien `~/.local/share/xenondash/runtime-<version>` vers `usr/share/xenondash`, exporté comme `XENONDASH_ROOT` (`ToolsRoot()`), d'où `recipe_build.py` déduit sa racine (chemins stables, runtime compris) ; il pose aussi
`XD_XENOSRECOMP`, `LD_LIBRARY_PATH`. Prérequis hôte, non embarqués : python3 3.11+, clang, cmake, ninja, GPU Vulkan, 40 Go libres (exigés par la recette ; Skate en pèse 0,6).
- `dashboards/2.0.13604.0-xam/e2e_jeux.sh` : Xvfb `:94`, lavapipe, HOME temporaire, import du firmware, lien vers le jeu, `taskset` 6 cœurs. Variables : `E2E_GAME` (obligatoire), `E2E_OUT`, `E2E_HOME`, `E2E_DISPLAY`,
  `E2E_CACHE_FROM` (cache copié, sans recompilation), `E2E_CORES`. Le HOME doit être sur un disque (une tmpfs de 16 Go est refusée par le contrôle des 40 Go ; `XD_MIN_DISK_GB` l'abaisse).
- `python3 -m unittest discover -s tools/tests -p 'test_library_*.py'` (`XD_TEST_TMP` : dossier temporaire ; ISO, GOD, STFS synthétiques dans `test_library_formats.py`).
- Référence (Skate en lien) : scan en 2 s, A -> recompilation à froid 25 min sous charge, « LANCEMENT de 45410813 », Skate natif à l'écran, retour au Dashboard, 0 FATAL.

**Kinect Adventures! (4D5308ED, XDK 2.0.11775.3), état au 30/11** : génération sans recette jusqu'à un jeu natif qui démarre (`ngpu_core on`, `D3DDevice captured`, ≈ 80 vues/s du fil de rendu, 4 026 shaders servis). Étapes ajoutées pour y arriver :
références D3D `kinect-4802` / `kinect-11775` (`tools/d3d_signatures/references.toml`) ; `Default.xex` trouvé sans tenir compte de la casse (`find_xex`, lien `default.xex` dans les caches extraits) ; boucle de réparation de la compilation
(`recipe_build.py`, identifiants `sub_XXXXXXXX` non déclarés : ajout aux fonctions utilisateur et aux en-têtes `xdgame_funcs.N.h`, 4 passes au plus) ; crochets sur les constructeurs de shader « en place » (`CreateVertexShaderInPlace` /
`CreatePixelShaderInPlace`, le jeu construit l'objet dans sa propre mémoire) ; patch XenosRecomp 0012 (shader invalide ou refusé par DXC écarté sans faire tomber le cache, `kill` de vertex shader omis, interpolants Normal/Tangent/Binormal/Color2+
aliasés, booléens sans nom lus dans `g_Booleans`, compteur d'entrées exact). Les shaders manquants sont consignés dans `missing_shaders/` puis servis à la construction suivante (3 245 collectés ; 31 restent refusés dont 6 par DXC).
Mise à jour 30/11 (suite) : **plus aucun des 3 245 shaders collectés n'est refusé** (contrôle d'en-tête exact : un pixel shader sans interpolant a 8 octets après `Shader`, pas 12 ; emplacements Vulkan `POSITION2/3` = 20/21, côté XenosRecomp et `ngpu_core`).
Le repli audio silencieux n'était pas cadencé (`audio_silent_realtime`, désormais activé dans `games/_generic/runtime.toml`) : sans périphérique ALSA le moteur ne rendait que 10 trames puis le jeu attendait l'audio ; avec la cadence il charge ses shaders et dessine.
`ngpu_core` gère la primitive 8 (liste de rectangles, 3 sommets par rectangle, 4ᵉ = v1+v2−v0 sur les champs flottants). Les dessins « primitive 8 / objet shader jamais créé » restants sont ceux du `Clear` interne de D3D (objet shader interne vide) : du bruit.
**Résultat (30/11) : le jeu affiche son intro en natif.** La cause du « rien affiché » : le jeu appelle la fonction interne de `Resolve` (`0x82C3BD90`, texture r8, point de destination r9) directement depuis huit fonctions, l'enveloppe publique (`0x82C3CED8`) seulement depuis trois ; sans `Resolve`
vu, aucun tampon avant. Les deux sont maintenant crochetées (`ResolveInner`, rôle validé de la famille `kinect-11775`, l'appel imbriqué dans l'enveloppe n'est pas compté deux fois). Résultat : 7 résolutions par image, première image 1280x720, ≈ 44 vues/s sous llvmpipe ;
captures : logo brodé « Microsoft Game Studios » (tissu texturé) puis « (C) 2010 MICROSOFT CORPORATION. » (vidéo d'intro `Adventures101.usm` décodée par le jeu). Autres corrections de la série : objets shader inconnus portant un conteneur enregistrés au dessin ;
liens `D:` / `GAME:` en majuscules (le SDK récent compare les liens en respectant la casse) ; trace `XD_NGPU_TRACE=1` enrichie (paires de shaders dessinées, décompte dessins/effacements/résolutions par `Swap`).
**SDK** : l'ancien `sdk/` (14/11) plante au bout d'une minute dans `InputSystem::RefreshDevices` (course entre fils, déjà corrigée dans `third_party/xenondash-sdk` depuis le 22/11) ; la construction a été validée avec un SDK reconstruit à part (`cmake --preset linux-amd64`,
préfixe séparé, `XD_SDK=<préfixe>`). Il faut réinstaller le SDK à jour dans `sdk/` (procédure REPRISE). *(Caduc depuis le 1er/12 : runtime dans `runtime/`, reconstruit automatiquement, voir technique.md.)*
**Kinect (30/11, soir)** : le jeu reste sur l'écran de copyright parce que son menu n'est piloté que par la Kinect (aucune entrée manette, `-NOCAMERA` ne change rien). Quatre défauts du SDK retenaient la bibliothèque NUI du jeu, corrigés sur la branche `xam-content-openfile` du sous-module `xenondash-sdk` :
`XamContentOpenFile` (montage des paquets STFS `Database.xmplr` et `NuiIdentity.bin.be`), messages XAM `0x2C009` / `0x2B004` / `0x2B001` acceptés (`0x2C00C` reste en échec voulu : le jeu retombe sur ses valeurs par défaut), `ObCreateObject` en échec propre,
`ObDereferenceObject(0)` sans effet (il fermait le handle de la vidéo d'intro et faisait afficher l'erreur « disque sale »). Résultat : NUI initialisée, le jeu interroge l'angle du capteur (`XamNuiCameraElevationGetAngle`) en boucle. Il manque un capteur : relier `PsCamDeviceRequest` à `common/src/kernel_kinect.cpp`
(capteur réel ou relecture d'enregistrement) et implémenter `LDICreateDecompression` / `LDIDecompress` (LZX des exemplaires de squelette).
Reste : menus et jeu (profil, Kinect : `XamAvatarManifestGetBodyType`, `NetDll_getsockopt`, message XAM `0x2B001` en stub), audio réel, jeu complet à vérifier sur machine avec GPU et son.
**Mode titre (XAM 13604 recompilé dans le processus du jeu), 30/11 au soir** : quatre causes de blocage trouvées et corrigées, chacune prouvée au débogueur.
1. *Gel après 7 images* : corruption du tas (mutex `lp_fence` de lavapipe écrasé, double libération) par deux fils pilotant deux périphériques D3D (`4004BC80` affichage, `400B5E80` NUI, plus `41F06C80`)
   à travers les globales de la façade générique. `front.cpp` : un enregistrement par périphérique (`DeviceRec`, `g_rec_mutex`), le travail des périphériques sans `Swap` rendu avant l'image
   suivante (`Frame::before`), borne de 256 Mo ; le crochet `Swap` et `GpuBeginShaderConstantF4` passent le périphérique ; le GPU nul publie la fence de chacun.
2. *Écran noir, fil principal dans `sub_82AFB5F8`* (`while (!XNetGetTitleXnAddr()) Sleep(100)`) : le jeu démarre XNet par `XexGetProcedureAddress(xam.xex, 80)` (`sub_82D8B350`) ; le noyau du SDK
   rendait le relais HLE (stub) au lieu de l'export de XAM recompilé. Mode titre : `XexGetProcedureAddress` sur xam.xex rend l'export recompilé (`TitleXamProcedureAddress`, `kernel_stubs.cpp`).
3. La pile XNet de XAM restait dans son état 6 : sa minuterie de 200 ms (`KeSetTimerEx(xnet+0x28, -200 ms, 200, DPC xnet+8)`) ne battait pas, l'accroche passait le KDPC comme routine **APC**
   à `XTimer::SetTimer`. `kernel_timers.cpp` : à l'échéance le DPC est mis en file (`KeInsertQueueDpc`, fil de répartition du noyau), pour `KeSetTimerEx` et `KeSetTimer`.
4. Toujours l'état 6 : la machine d'états (`sub_8192CEF0`, états 1 et 6) attend le bit `0x10000` de `NicGetLinkState` (état du lien déterminé, masqué par `XNetGetEthernetLinkStatus`). Rendu : `0x10000`
   (déterminé, pas de lien) ; XNet passe à l'état 0, drapeaux `0x80000011`, `XNetGetTitleXnAddr` = ETHERNET | TROUBLESHOOT, comme une console sans câble.
Aussi : rôle facultatif `InsertCallback` (`d3d_match.py`, famille `kinect-11775` : `0x82C25480`, appelé par la NUI du jeu `sub_82D24290`), relayé par le GPU nul générique (fil `native-gpu-callbacks`) ;
avant, un seul rappel inséré, jamais appelé. **État observé** : boucle principale du jeu (`sub_82B05620`), environ 60 images/s présentées, capteur réel à 30 i/s (profondeur et couleur),
inclinaison -25° puis 0°, NUI qui tourne (≈ 90 rappels GPU/s), boîte de démarrage du HUD fermée, `XN_SYS_UI` revenu à 0. **Mais l'image reste noire** : un seul dessin plein écran par image
(vs `3EA3E5DD863CF47C`, ps `788DFF622882F233`), image du jeu noire avant la composition du HUD (vérifié au débogueur), ni logo ni copyright.
**Blocage suivant, non résolu** : la tâche de la boucle principale (objet `0x417DFA00`, vtable `0x82247198`, mise à jour `sub_82A39248` → `sub_82C4BE18` → `sub_82C5BCE8`) n'avance pas. Les imports
XAM scrutés (≈ 15 s) : `XamUserGetDeviceContext` (utilisateurs 0 à 3 → `0x8007048F`, aucun profil connecté en mode titre), `XamXStudioRequest` (`0x1004` → E_FAIL, outil Kinect Studio absent),
`XamNuiCameraTiltGetStatus`. Pistes : (a) le travail GPU de la NUI n'est pas relu (`ReadResolvedNow` du Dashboard) : la façade générique rend ce travail au `Swap` suivant, après que les rappels
ont été appelés, la NUI lit donc une mémoire périmée ; il faut rendre le périphérique NUI au point du rappel et relire ses Resolve (pavage, boutisme) avant de mettre le rappel en file ;
(b) aucun profil connecté (le mode HLE en avait un ; l'intro s'affichait alors) ; (c) textures 1D ignorées (`dimension 0 format 24/25/26/6`).
**Suite (30/11, nuit) : intro, écran « espace de jeu » et copyright affichés en mode titre.** Cause de l'image noire, prouvée au débogueur : un fil du jeu
(`sub_82C87A10`) attend par `NtWaitForMultipleObjectsEx(WaitAny)` son écouteur de notifications de XAM et deux événements. L'écouteur est un objet que XAM recompilé
crée par `ObCreateObject` / `ObInsertObject` (`sub_8187D9A8`, type `0x81BE1014` « Notf », handle `0xF9000040` de `kernel_ob.cpp`) ; le SDK ne connaît pas ces handles et
rendait `0xC000000D` sans attendre, environ 2 700 fois par seconde : le jeu ne lisait aucune notification et ne quittait pas son chargement (dernier fichier ouvert :
`AvatarAssetPack:\`). `kernel_ob.cpp` sert maintenant `NtWaitForSingleObjectEx` et `NtWaitForMultipleObjectsEx` pour ses handles comme le noyau de la console :
l'objet attendu est celui du champ `DefaultObject` du descripteur de type (+0x14 : décalage dans le corps s'il est positif, ici l'événement à corps + 0xC ; adresse
d'un objet global sinon). Résultat : logo « Good Science », écran « espace de jeu » (silhouettes devant la télévision), puis « (C) 2010 MICROSOFT CORPORATION. »,
où le jeu attend un joueur Kinect (comme en HLE).
Profil : `session.txt` (`xuid0=<XUID>` dans `~/.local/share/xenondash/xam/`, écrit par le Dashboard au lancement) est lu en mode titre et `XamUserLogon` rejoué dans
XAM recompilé (`[session] connexion rejouée … 0x00000000`) ; `XamUserGetSigninInfo(0)` réussit. `XamUserGetDeviceContext` échoue toujours : c'est la table des
périphériques vocaux de XAM (`sub_818AD508`, `XVoicedSendVPort`), vide sans casque, normal ; le HLE du SDK rendait un succès pour l'utilisateur 0.
NUI et GPU : `InsertCallback` rend désormais, avant de mettre le rappel en file, le travail soumis avant lui (périphérique appelant et périphériques sans `Swap`) et relit
ses Resolve en mémoire invitée (pavage, endianness de la texture de destination, comme `NuiResolved` du Dashboard) ; le fil appelant attend. Kinect Adventures! insère
ses rappels (`82D23FF8` type 1, `82D1F6C8` type 0) sur le périphérique d'affichage juste après le `Swap`, sans travail entre deux : rien à rendre. Seules deux relectures
au démarrage (64x30, `0x14D40000`, appel `82D4C700`, périphérique `41F06C80`) : avec le rejeu `rec3` (aucun squelette suivi, voir kinect.md) la NUI du jeu ne lance
pas de travail GPU par image ; à valider avec une personne devant le capteur réel (ou `rec4`). Textures : `k_16` et `k_16_FLOAT` (images de profondeur) ajoutées à
`ngpu_core`.
**1er/12** : `ngpu_core` lit les textures **1D** (largeur sur 24 bits, rangée unique non alignée sur 32, toujours linéaires, sans mips empaquetés, comme
`GetGuestTextureLayout` du SDK ; échantillonnées comme une 2D d'une rangée, comme le fait XenosRecomp) et **`k_DXT3A_AS_1_1_1_1`** (format 61 : blocs 4x4 de
8 octets, 4 bits par texel, bit 3 = R, 2 = G, 1 = B, 0 = A comme `pixel_formats.xesli`, développés en RGBA8). Ces dernières sont la pyramide d'images de la NUI
(160x120, 640x240…), plus rejetées. Restent ignorées quelques 1D plus larges que 16 384 (formats 6 et 26, constantes visiblement périmées ; le SDK ignore lui aussi
les 1D au-delà de 8 192). L'hypothèse « masque DXT3A ignoré = titres superposés » est **réfutée** : la superposition persiste avec ces textures.
**Vidéo en flux** : le budget de 5 ms par image des mises à jour de texture différait des plans Y/U/V/A de la vidéo (2048x1024, réécrits à chaque image, deux jeux
alternés) : plans de trames différentes, fond noir et fantômes. Une texture réécrite dans les 8 dernières images n'est plus différée (`Texture::upload_frame`) ;
mesuré : les 8 plans téléversés à chaque image, aucun report sauf l'atlas de glyphes, intro et dessin de la pièce cohérents.
**Superposition des textes de l'écran « espace de jeu »** (« CLEAR YOUR PLAY AREA! », « IF SPACE ALLOWS, PLAY SIDE-BY-SIDE! » mêlés), cause établie côté
rendu : chaque image fait 3 dessins (vs `3EA3E5DD863CF47C` : vidéo `C42B0F227AE6FB55`, puis deux textes `5F942217C3D6625A` en sommets en ligne, un quadrilatère par
glyphe pris dans un atlas `k_8` 1024x1024 écrit par le processeur), **sans aucun effacement ni Resolve avec effacement** (traces `DASH_NGPU_CLEARLOG=1`,
`DASH_NGPU_DRAWTEX=<s>` + `DASH_NGPU_DRAWTEX_VERTS=1` ; les 10 appels de `Clear` du jeu passent tous par la fonction crochetée, pas de chemin interne comme pour
`Resolve`). Le plan A de la vidéo est nul hors des traits de la pièce (vidé) : la vidéo est un calque transparent, et les textes des images successives
(animations d'échelle) s'accumulent dans la cible couleur, qui garde son contenu d'une image à l'autre comme l'EDRAM. Non tranché : ce que montre la console
(même accumulation, ou EDRAM réécrite entre deux images par un autre périphérique, NUI ou HUD de XAM) ; à comparer avec un oracle ou une capture de console.
Shaders NUI encore refusés par DXC (`254D11F9618BF423`, `474372609840CE90` : `i16` non déclaré, `&&` sur des vecteurs) : 2 dessins de segmentation NUI ignorés.
**Démarrage de la NUI du jeu** (« absent 1 fois sur 3 ») : **non reproduit** sur la construction courante, 19 lancements sur 19 avec capture du périphérique
(`41F06C80`/`41FD6C80`), plus de 1 000 rappels GPU et relectures : traces actives ou non, processeur limité à 3 puis 2 cœurs (`taskset`), 12 fils de charge, sans
`session.txt`, arrivée du capteur retardée de 10 s (`DASH_KINECT_ARRIVAL_DELAY_MS`, diagnostic : la NUI est capturée avant l'arrivée, l'hypothèse « titre plus
rapide que XAM » est réfutée). Machine d'états du capteur dans XAM (`0x81C2B2A4`) 0→1→3→7→8→9→10→11→12 à chaque fois. Les échecs observés datent des
constructions antérieures à `a636834` / `13d88a7` (journaux effacés par la reconstruction sur place) : cause non prouvée, à revérifier avec le capteur USB.
**Sans capteur** (`DASH_KINECT=0`) : XAM affiche « Kinect — This game requires a Kinect Sensor » (Exit Game), puis « Exit To Dashboard » (Yes/No), comme la console.
Yes : XAM appelle son propre `XamLoaderLaunchTitleEx` (lr `0x9010F510`), `XamAppUnloadStack`, `ExTerminateTitleProcess` puis `XexLoadExecutable("\SystemRoot\dash.xex")` ;
`ExTerminateTitleProcess` était un stub et le jeu continuait (copyright). Désormais, en mode titre, le titre est terminé au chargement suivant (`dash_launch.cpp`,
`TitleModeLoadAfterTermination`) : session écrite, processus terminé (code 0), le superviseur relance le Dashboard. Un autre exécutable que le Dashboard n'est pas
pris en charge (journalisé, retour au Dashboard). Hors mode titre (Dashboard, éditeur d'avatar), `ExTerminateTitleProcess` ne fait rien, comme avant.
Non-régression du Dashboard (variante `-xam` reconstruite avec ces changements de `common/` et `ngpu_core`, rendu natif lavapipe, 60 s) : canal Welcome affiché, aucune erreur.
Le 1er/12 : `banc_suite.py` sur la variante `-xam` reconstruite : **OK**, 10 points de contrôle identiques aux références, 0 ligne `[error]` (un premier passage KO venait
d'un `session.txt` laissé par un essai de Kinect Adventures! : profil déjà connecté au démarrage ; à effacer avant le banc). Skate sur recette, reconstruit (`59320b0a…`)
contre la construction du 24/11 (`be450851…`), 60 s, mêmes touches : mêmes écrans jusqu'à « Choisir skateur », même cadence (≈ 9,7 i/s sous lavapipe pendant une
compilation), mêmes journaux. Skate en mode générique était refusé (« décalages du périphérique non lus : pixel_shader ») depuis l'ajout de la famille `kinect-4802` :
`SetPixelShader` y a le même score que `skate-5632` mais un contrôle en échec ; à égalité, `d3d_match.py` retient désormais la famille dont les contrôles passent.
Skate générique reconstruit (`89e1d3ca…`, 1 007 s) : 1er lancement image noire faute de shaders (142 collectés), puis `--stages shaders,compile` et 2e lancement :
menus natifs (« Attention : aucun profil skate trouvé »), aucun dessin ignoré, ≈ 6,6 i/s contre 9,7 sur recette (pas de mesure générique antérieure pour comparer).
Le jeu en zone ouverte (flux de textures) n'a pas été atteint au banc.
Outils de diagnostic employés (hors dépôt) : préchargement `PR_SET_PTRACER_ANY` pour attacher gdb, lecture de `/proc/<pid>/mem` (mémoire invitée à `0x100000000`), points d'arrêt Python gdb
sur `dash::xamredir::CallModuleImport` (décompte des imports) et sur `XNotifyGetNext` de XAM (`sub_8187DA88`).

## 7. Reste à faire

- Trials Fusion : shaders absents de l'ombre ; Dashboards 13604 et 17559 : références Clear, VblankHandler (13604) et Swap (17559) manquantes ; fibres XAPI à appliquer.
- Fonctions par pointeur : rendre « fonction non enregistrée » non fatal pour consigner toutes les adresses d'une partie, puis un seul codegen ; analyse du flot pour `lis/addi`.
- Décompression des archives (RefPack, zlib) ; reprise du cache de pipelines ; codegen incrémental ; Skate en façade générique ; recettes Trials (Fusion : module PM4 optionnel) ; `--container`.
- Non vérifié : ISO/GOD/STFS recompilés de bout en bout (seule la source « dossier » l'a été) ; tuile My Xbox et « All Games » ; options données à l'AppImage non rejouées à la relance par `$APPIMAGE`.
- Skate : copie CPU vers le présentateur (1280x720 fixe), gamma 1,16 approximé, MSAA, capture/rejeu `.sk1c` non repris.

Historique détaillé avant condensation : `git show d96c252:docs/nxe_jeux.md`, `git show d96c252:docs/recompilateur_generique.md`, `git show d96c252:docs/recettes.md`, `git show d96c252:docs/bibliotheque.md`.
