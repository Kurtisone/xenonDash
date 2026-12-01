# Archive : technique.md (récit et correctifs datés)

> Archive, ne pas lire sauf besoin. L'état courant est dans `docs/technique.md`.

## Noyau et HLE : correctifs et causes

**Runtime (`runtime/`, ex-fork ReXGlue `xenondash-sdk`)** :
- `xmemory.cpp` : la table des fonctions indirectes allait toujours dans le tas `0x8xxxxxxx` ; `dash.xex` est en `0x92000000` : choisir le tas qui contient l'adresse.
- Clavier (`src/input/mnk/`) : aucun événement de touche n'était produit ; les XUI ne lisent que `XamInputGetKeystrokeEx` : événements synthétisés depuis l'état manette, appuis brefs mémorisés.
- `function.h` : arguments entiers lus sur 32 bits (un XUID `B13EBABEBABEBABE` devenait `BABEBABE`) : registre complet pour les `u64`, pointeurs sur 32 bits.
- `KeInsertQueueDpc` ne dispatchait pas (`assert_always`, DPC seulement mise en file) : le D3D 17559 soumet ses tampons imbriqués par DPC, d'où l'écran noir et le fence 0x0D jamais publié ; la DPC s'exécute maintenant sur le fil « Kernel Dispatch » (`8eb253f`).
- `XeCryptHmacSha*` implémentés (étaient des stubs) ; imports sans thunk (adresse 0) ignorés au codegen (7258) ; `LoadUserModule` charge `libXXX.so` à côté de l'exécutable ; `KeBugCheck` fatal ([REPRISE.md](../REPRISE.md)).
- Runtime unifié (ex-branche `main` du fork, ex-`unified`, 11 commits au-dessus de `c94f5eb`) : travaux de Skate1Native et de Trials (`linux-android/0001..0008`) ; conflit `mnk_input_driver` résolu en gardant la file de touches liées de Skate puis la synthèse depuis la manette ; D3D12 écarté.
  Reste : isoler l'émulation GPU (`REX_GPU_EMULATION=OFF`).
- XenosRecomp unifié : `patches/xenosrecomp/` (série) + `tools/build_xenosrecomp.sh` (clone amont `990d03b`, ≈ 30 s) : clés de microcode et SPIR-V brut (Skate), tables de constantes absentes (Dashboard), export mémoire/LOD/`cube` (Trials, `XENOS_RECOMP_TRIALS=1`).
  Les clés de cache doivent inclure l'empreinte de la série et ces variables.

**Runtime (`common/`)** :
- Audio : sans pilote, le Dashboard désenregistre `XuiSoundXAudio` et ses scènes échouent (`0x80300004`) : `null_audio.h`, cadencé à 48 kHz.
- `DashAppBase::OnPostSetup` remet l'image de l'exécutable en lecture/écriture (le 17559 écrit dans ses ressources XEX : faute en boucle).
- `KeGetImagePageTableEntry` : le Dashboard teste le bit 0 de l'entrée, le runtime y mettait l'indice de page (`KeBugCheck(0xF7)` une page sur deux) ; `KeQueryInterruptTime` renvoyait 0 : horloge monotone en 100 ns (`kernel_stubs.cpp`).
- `setjmp`/`longjmp` du CRT (Lua) à déclarer dans `dash_overrides.toml` (sinon `longjmp` « revient » et le Dashboard appelle `exit()`) : 13604 `0x9288D320`/`0x9288CEF0`, 17559 `0x9291C760`/`0x9291C330`.
- Stubs du runtime qui renvoient leur 1er argument (valeur aléatoire) à remplacer : `XamGetLanguage`, `XamGetDashContext`/`XamSetDashContext`, `XamIsNuiAutomationEnabled`, `XamNuiIsDeviceReady`, `XamGetStagingMode`,
  `XamGetLanguageLocaleFallbackString` (`en-US`), `XamGetLanguageTypeface` (`file://media:/SegoeXbox-Light.xtt`), `XamIsSystemTitleId`/`XamIsXbox1TitleId` (le « vrai » faisait de tout jeu un titre système : exception C++ fatale dans Achievements).
- `XamBuildLegacySystemResourceLocator` : le localisateur `file://media:/shrdres.xzp#X` est coupé à la barre oblique par ce XUI ancien ; renvoyer `file://media:\shrdres.xzp#X` (`dash_profile.cpp`).
- 17559 : ressources `langpack://L..<nom>.xzp` servies par `XamPackageManagerGetFilePathW` (`media:\<nom>.xzp`), XZP extraits de `dash.xex` à l'import (35 fichiers).
- Profil et Recent Games (13604, 17559) : le hub sonde toutes les 5 s les réglages `0x63E80044`, `0x7008004F`, `0x61180050` (le runtime échoue en bloc si l'un est inconnu), puis `XamUserGetUserTenure`, `XamUserGetSubscriptionType`,
  `XamProfileFindAccount`, `XamUserGetIndexFromXUID`. Sans profil « reconnu », la Games Library n'énumère pas. `dash_profile.cpp` déclare les réglages, `dash_user.cpp` répond (profil local hors ligne, `xuid_online = 0`).
- `XLIVEBASE 0xFC/0x58003` (17559) : répondre « succès » laisse le hub sur un fond vide ; l'échec est conservé.
- Polices : le Dashboard ouvre `XenonJKLatin.xtt` ; sans elle, 20 000 échecs `0xC000000F` et tuiles sans texte. 13604 : la mise à jour n'a que des `.xttp` (jamais lus) : polices 6770 ou XeBuilds en substitution.
  Glyphe Gamerscore (U+E00A) : seulement dans `XenonSCLatin.xtt` (13604) ; `dash_font_patch.cpp` ([REPRISE.md](../REPRISE.md)).
- `xam.xex` 13604 chiffré avec la clé XEX1 : `tools/xex_rekey.py` la déchiffre (vérifiée par le SHA-1 du premier bloc) et rechiffre avec la clé retail dans un XEX dérivé sous `work/`.
  Les `xam_*.xex` de `firmware/xebuild-xam/` (6683 à 7357) se déchiffrent de même : piste pour recompiler XAM des versions Blades (non explorée ; 6770 reste base 1888 + delta).
- Fuseau horaire, KeBugCheck, stubs de sortie, fibres : [REPRISE.md](../REPRISE.md) et [xam_recompile.md](xam_recompile.md).

## Porter une nouvelle version

`tools/port_dashboard.sh <mise_à_jour|STFS|dash.xex> <version> [--flash-dir <modules XeBuilds>] [--shrdres-xam <xam.xex complet>]` enchaîne les étapes (`--stages`,
`--from-stage`, `--no-smoke`, `--dest`) ; fichiers intermédiaires et journaux dans `work/port/<version>/`, code de retour non nul à la première étape en échec.

| Étape | Action |
|---|---|
| `extract` | extraction STFS (`tools/stfs.py`), repérage de `$flash_dash.xex` |
| `assets` | `assets/dash.xex`, `assets/flash/` (modules, polices), `shrdres.xzp`/`gamercrd.xzp` convertis (`xex_resource.py`, `xzp_alias.py`) ; pour 13604 et 17559, les XZP viennent du `$flash_xam.xex` de la mise à jour |
| `pe` | `tools/xexinfo` : image PE décompressée, base, sections |
| `scaffold` | gabarit `tools/templates/dashboard/` ; n'écrase rien (`--refresh-template` pour forcer) |
| `codegen` | `rexglue codegen` en boucle : chaque *UnresolvedCall* ajoute sa cible ; `find_ptr_funcs.py` + `filter_inside.py` ajoutent les fonctions atteintes par pointeur ou `lis/addi` (continuations de `catch` et tables SEH écartées) ; sortie `overrides.toml` |
| `build` | compilation ; imports d'ordinal inconnu : `src/auto_stubs.cpp` (`REX_STUB_RETURN(..., 0)`) puis nouvelle compilation |
| `smoke` | Xvfb + lavapipe, 40 s, capture ; échec si `dash` meurt, ligne `FATAL`/`[critical]` ou capture uniforme (`--reference-png`) |
| `compare` | avec `--compare-with <projet>` : tables de fonctions et overrides |

Corrections manuelles : `dash_overrides.toml` (bornes, `[[midasm_hook]]`, `setjmp_address`/`longjmp_address`) et `src/*.cpp`. Les continuations de funclets `finally`
(terminées par un `b` vers la fonction parente) sont déclarées par l'outil. Critère P2 vérifié : 6770 régénéré = mêmes 24 669 fonctions, code identique, capture équivalente, aucun FATAL.
`libcrypto`/`python3-cryptography` : `xex_rekey.py` en dépend (repli sur libcrypto puis Python pur).

## Profil joueur, succès et contenu

Profil local (`common/src/dash_profile.cpp`) : utilisateur 0, XUID `B13EBABEBABEBABE`, connecté localement ; `--dash_gamertag` (15 caractères, « Joueur »), `--dash_gamerscore=N` (-1 : somme des GPD), `--dash_reputation=0..5`,
`--dash_gamerzone=0..4`, `--dash_gamerpic=0..12` (13 images par défaut de `shrdres.xzp`) ; données dans `<game_data_root>/profiles/<XUID>/` (`gamerpic.png` 64x64 de moins de 16 Ko). Le Gamerscore n'est lu qu'après l'image
(sans image, pas de Gamerscore) et tous les réglages demandés par la carte doivent exister (`ApplyProfileSettings` ajoute `0x10040001`, `0x1004003A`).

Succès et jeux joués : fichiers **GPD** (XDBF ; `dash_gpd.h`, `dash_achievements.cpp`) : `FFFE07D1.gpd` (jeux joués, icônes) et `<TitleID>.gpd` (succès, images `0x8000` = icône). Sources : paquet de profil réel extrait par `tools/stfs.py`,
`tools/make_test_gpd.py` (démonstration), `tools/spa_to_gpd.py` (SPA du XEX d'un jeu ; `--earned id,id`). `XamReadTile`/`XamReadTileEx` partagent la même recherche d'images. Achievements d'un jeu = interface de XAM
(`XamShowAchievementsUI`, vers XAM : [To-Do](../../PLAN.md)).

Contenu (`dash_content.cpp`) : arbre de paquets STFS `profiles/<XUID>/Content/<TitleID>/<ContentType>/<paquet>` (partagé : `profiles/0000000000000000/`) ; types `00000001` sauvegarde, `00000002` téléchargement, `00080000` démo, `00030000` thème,
`00020000` image de joueur, `00010000` profil. Remplace les implémentations du runtime : `XamContentAggregateCreateEnumerator` (élément 0x150 : `XCONTENT_AGGREGATE_DATA` + taille BE64 en `+0x148`), `XamContentCreateEnumerator(Internal)` (0x134),
`GetMetaDataInternal` (en-tête STFS `0x344..0x971A`), `GetLocalizedString`, `DeleteInternal`, `CopyInternal`/`MoveInternal` (appareil non inscriptible : `ERROR_ACCESS_DENIED` ; même appareil : `ERROR_ALREADY_EXISTS`),
`XamProfileLoadAccountInfo` (liste de profils du Dashboard bâtie sur les contenus `0x10000` : un paquet virtuel du profil local est ajouté, sinon « Unknown Profile »), `XamUniSortCmpString` (UTF-16BE ; le stub renvoyait r3 et donnait une ligne par paquet).
Stored Game Items n'est pas filtré par jeu : c'est le comportement du Dashboard 6770 (scène `DeviceSelector.xur` sans paramètre), pas un défaut. Downloads ouvre le Marketplace en ligne (non simulé). Suppression vérifiée de bout en bout.
Import : `tools/content_import.py info|import|list` ; données de test : `tools/make_test_content.py`.

Imports du Dashboard 6770 : `XamLoaderLaunchTitle` (`0x9273988C`), `LaunchTitleEx` (`0x92739FCC`), `GetMediaInfo` (`0x9273A05C`), `SetLaunchData`/`GetLaunchData`, `GetDvdTrayState`, `GetPriorTitleId`, `TerminateTitle` ; `sub_921152A8` enveloppe `LaunchTitle`
(chemin NULL = lancer le disque ; jetons `XLNI_DET_MEDIA`, `XLNI_DASH_ARCADE`) ; `sub_92274218`/`sub_9229E428` : données de lancement de type 38 (relance d'un titre système).
Disque réel (à faire, `\Device\CdRom0`) : le Dashboard dépile `0x8000000D` (paramètre = type de média, 1 = jeu), ouvre `\Device\Cdrom0\default.xex`, vérifie l'en-tête XEX2 (clés `0x40006`, `0x2FF`, `0x3FF`, `XexTransformImageKey`) et demande
à XAM (`XMsgStartIORequest(0xFB, 0xB003C)`) le nom (UTF-16, 40 caractères) et l'icône PNG (16 384 octets au plus).

**Bouton de disque et « My Games »** (`dash_library.cpp`, `dash_content.cpp` ; 6770 puis 13604) : la Games Library est une scène « Arcade:: » (`2500_LiveArcadeHome.xur`) ; pour chaque contenu Arcade (`0xD0000`), une tâche `CLoaderTask`
(vtable `0x9201F8B8` ; `sub_9222C608` par type, `sub_9222B550` vérification commune) appelle (1) `XamContentGetAttributesInternal` (doit **réussir**, 36 octets : le stub qui renvoyait son argument grisait My Games) ; (2) `XamContentCreateInternal`
(`3` = ouvrir l'existant) ; (3) lit `Content<n>:\ArcadeInfo.xml` en **UTF-16 big-endian avec BOM** (`sub_92224fe0` ; un UTF-8 est lu comme du bruit) : `TitleInfo` (`Id Name Path ImagePath MaxCred ScoreName CameraEnabled ContentNotDownloadable`), `Description` ;
(4) `XamContentClose`. Les jeux `library = true` deviennent des éléments virtuels (répertoire temporaire `xenondash-content-<uid>/<TitleID>/` monté par `XamContentCreateInternal`). **Play Game** appelle `XamContentLaunchImageInternal`
(`sub_921A6128`) ; hors registre : « Game Not Found ». La date « dernier joué » est mise à jour sur place dans `FFFE07D1.gpd`. Suite 13604 : [jeux.md](jeux.md).

**Portabilité** (mesurée avec les paquets de SteamOS 3.9 stable : glibc 2.43, libstdc++ 16.1 = `GLIBCXX_3.4.35`) : la machine de build a glibc 2.44 et libstdc++ 16.2.
- `librexruntime.so`, `dash`, `libLLVM`… exigeaient `sqrtf`/`atan2f`/`acosf`/`asinf`/`log10f@GLIBC_2.43` et `cosh`/`sinh@GLIBC_2.44` (fonctions réversionnées par glibc,
  l'ancienne version `GLIBC_2.2.5` existe toujours) : `tools/appimage/glibc_compat.py` réécrit ces entrées de version vers `GLIBC_2.2.5` dans tous les ELF de l'AppDir
  (sauf le sysroot) et signale ce qui ne peut pas l'être (rien aujourd'hui ; journal `work/appimage/glibc_compat-<v>.log`, seuil `GLIBC_MAX`, défaut 2.41).
- `libstdc++.so.6` et `libgcc_s.so.1` de la machine de build dans `usr/lib/compat` (`needs` = `GLIBCXX_3.4.36`) : l'AppRun ne les met dans `LD_LIBRARY_PATH` que si la
  libstdc++ de l'hôte n'a pas cette version (une plus récente de l'hôte reste prioritaire, Mesa la partage).
- Laissés à l'hôte (ldd) : `libvulkan.so.1` (+ pilote Mesa : le Vulkan natif du Deck, RADV sous Gamescope ; aucun ICD forcé), `libX11`, `libxcb`, `libXext`, `libSM`, `libICE`,
  `libudev`, `libuuid`, `libwayland-client`, `libffi` ; SDL3, ffmpeg, spdlog sont statiques. `libusb-1.0` est embarquée.
- Seule exception restante : `toolchain/lib/libcurl.so.4` (chargée par cmake) exige `__memset_explicit_chk@GLIBC_2.43` (fonction fortify sans ancienne version) :
  la recompilation de jeux demande SteamOS ≥ 3.9 (glibc 2.43) ; le Dashboard lui-même n'en dépend pas.
- Toolchain : binaires réels dans `toolchain/real/bin` (cmake exige un dossier `bin` dont le parent contient `share/cmake` ; `real/lib` et `real/share` sont des liens
  vers `../lib` et `../share`, où clang trouve aussi `lib/clang/<ver>`), modules CMake 4 copiés depuis `/usr/share/cmake` (sans numéro de version).

