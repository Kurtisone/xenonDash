# Rendu natif : `ngpu_core`, façades D3D, shaders

Niveau D3D, ✗ PM4/émulation : fonctions D3D XDK (liées statiquement) → code hôte → Vulkan. `xenos` = oracle (`DASH_NGPU_DISABLE=1 --gpu_plugin=xenos` en build natif ; build `-DDASH_NATIVE_GPU=OFF` pour les versions qui ont l'option). Consommateurs : 13604 (principal, natif d'office), 6770, Skate.

## Architecture

```
dash.xex D3D → d3d_trace.cpp (remplace alias faible sub_X ; __imp__sub_X=original) → ngpu_hook_X (façade) → DrawCall/ClearCall/ResolveCall + ombre device
 → ngpu_core (Renderer, plume/Vulkan) → image A2B10G10R10 (1 image de retard) → présentation
xam.xex D3D 2099 → src_xam_d3d/ + hud_front.cpp → 2e instance ngpu_core → 852x480 superposé
```
- `app.h` vide `config.gpu_plugin` → runtime détaché (fenêtre SDL), runtime non modifié.
- Profil `NGPU_PROFILE` (défaut 6770 ; 13604 via CMakeLists) : `profiles/{dash6770,dash13604,hud_xam13604}.h` (`NGP_*`).
- GPU nul : fil publie « consommé » (`*(dev+fence_ptr)`), fil vblank 60 Hz → handler invité. `CreateDevice` original. Attache attend `fence_ptr`≠0.
- Synchrone sous verrou (noyau non thread-safe) ; ombre copiée à chaque appel, noyau sans état D3D.
- Adresses d'une nouvelle version : `d3d_match.py` + validation manuelle.
- Trace : `d3d6770_entries.inc` (3281), `d3d13604_entries.inc` (1492), `avatar13604_entries.inc` ; `DASH_D3D_TRACE`, `DASH_D3D_SEQ=n`, `DASH_D3D_FIND{SHADER,DECL}`.

```
ngpu_core/ CMakeLists (ngpu_core STATIC + plume ; NGPU_BUILD_REPLAY ; volk renommé ngpu_vk*) ; THIRD_PARTY.md
  src/ renderer (EDRAM, resolves, détuilage, buffers, pipelines, bindless) ; xenos_decode.h ; shader_provider.h ; profile.h ; device (Core) ; device_layout.h ; shaders/ (tools/compile_native_shaders.sh)
  profiles/skate1/ (référence, non compilé sauf profile.h + cache) ; third_party/plume ; tools/{replay (.sk1c, jamais exécuté), d3d/capture.py}
native_gpu/src/ front_profile.cpp (13604) front6770.cpp (NGPU_CORE=ON) hud_front.cpp null_gpu.cpp hooks_frame.cpp guest_tex vk_backend (SDL) dash_guide_front.cpp ; hooks_draw.cpp+vk_backend = ancien 6770 (NGPU_CORE=OFF)
```

## API noyau

```cpp
native_gpu::Core core; core.Initialize(physical, container_lookup, watcher, profile, &err);
core.shaders().AddFile(key,"x.spv"); // |AddBlob ; key=XXH3-64 microcode (XENOS_RECOMP_MICROCODE_KEY)
auto& r=core.renderer(); r.BeginFrame(); r.Clear(c); r.Draw(d); r.Resolve(rc); r.EndFrame(front_addr);
// r.presented() WaitIdle() SetRenderScale SetWidth SetGammaRamp LoadPipelineCache ReadResolved
```
- Ombre canonique (`xenos::DeviceState`, BE) : fetch `+480` (32×24), const VS `+780`, PS `+1780`, bool `+2780/+2790`, registres `+10368`(2000) `+10444`(2100) `+10528`(2180) `+10548`(2200) `+10596`(2280) `+10680`(2300) `+10832`(2380).
- `DrawCall` : clés VS/PS, prim Xenos {1,2,3,4,6,13}, partie physique VS patchée par D3D (vfetch), `indices_address`|`inline_indices`, `inline_vertices`, `has_scissor/scissor`.
- `Resolve` : dest `RB_COPY_DEST_BASE/PITCH` (2319/231A). Resolve recadré (grilles avatar) : rect multiple de 32 débordant le pitch sans point dest → tuiles 32x32 depuis `(y/32)*pitch/32+x/32` (base+n*1000), image autonome de la taille du rect.
- Constantes de boucle PS `i16..31` : `SharedConstants.pixelLoops` (+1312), patch 0010 ; `SHADER_VERSION` 2.
- `ShaderProvider` : `Map` (fichiers) | `Static` (Skate). `PhysicalWriteWatcher` (pages protégées). `Profile` : `interface_/corner_vertex_shaders`, `scene_pitch_min/max` (vide au Dashboard).

## Dashboard Kinect 13604 (`front_profile.cpp`), D3D 2.0.20158

Famille `dash-13604` (`d3d_signatures/references.toml`) ; `d3d_match analyze` (mesuré 2/12) : supported, 11/11 requis, 3/4 optionnels (✗ `GpuBeginShaderConstantF4`), 25/35 rôles ≥0,85 ; avec `--exclude dash-13604` : supported aussi (23/35). Circulaire pour les adresses ; preuve = rendu.

| rôle | adresse | détail |
|---|---|---|
| Begin/EndVertices | `927E0A58`/`927E0A48` | (dev,prim,n,stride)→ptr ; const `+1920/+6016` |
| DrawVerticesUP | `927E0F18` | enveloppe Begin (End fondu `+13652→+48`) |
| DrawIndexedVerticesUP | `927E14A0` | (dev,prim,min,n,nIdx,idx,fmt,verts, stride `r1+84`) |
| DrawVertices/Indexed | `927E1540`/`927E1958` | index buffer `+12612` |
| ClearF | `92195E98` | (dev,flags,rect*,color4f*,f1=z,r8=stencil) ; ← `92195FC0`, BeginTiling |
| BeginTiling | `92196370` | ClearF(63) ; non suivi |
| Resolve | `921A6908` / interne `921A57B8` (+2 args) | `RB_COPY_DEST_BASE +10780` ; Swap public `9218F138` |
| Swap | `9218EAB0` | VdSwap |
| CreateVS/PS | `9219D0F0`/`9219CF08` | VS : en-tête 40 + 832 vfetch, virtuel `+872`, microcode physique patché `+32` ; PS : virt `+40`, phys `+24` |
| SetVS/PS | `9219C8C8`/`9219C6C0` | `dev+12872/+12868` |
| SetTexture | `92191348` | fetch `dev+(stage+48)*24` |
| Vblank | `9218E290` | ← `92196F30`, compteur `+16760` |
| WaitFence/Drain/Second | `92197358`/`92196CA8`/`92196C10` | `+10896 +10908 +60 +4` |

- Canonique sauf `vertex_shader 12872`, `pixel_shader 12868`, `index_buffer 12612` (`Canonicalize`). Constantes/fetch écrits direct dans le device → ✗ hooks Set*ConstantF/SetTexture. Clip planes `dev+10272` (6×f4) hors ombre.
- Hooks : GPU nul+vblank, BeginVertices (clos au prochain appel D3D suivi), DrawIndexedVerticesUP, Draw(Indexed)Vertices, ClearF, Resolve, Swap. Microcode VS lu après l'original ; 4e sommet des rect lists déduit des vfetch ; objets shader lus en mémoire au 1er dessin.
- Clip : `PA_CL_CLIP_CNTL`(2204) bits0-5 (`0008000F`), 2 plans opposés = fente nulle ; SPIR-V sans `ClipDistance` → plans axiaux → scissor ; vide = dessin sauté ; obliques ignorés (signalés).
- Dessin sans PS (`ps_key 0`) = passe depth/stencil (pipeline sans fragment) ; avatar My Xbox 6/image (vs `410C3FD0/410C44E0`, color mask 0, LEQUAL). Sans PS avec écriture couleur : ignoré, signalé 1×.
- dashnui : `InsertCallback` relayé (`null_gpu.cpp`, fil `native-gpu-callbacks`) → `kinect.md`.

## HUD XAM (`NGPU_HUD`, 2e noyau)

Détail → `xam_recompile.md`. Layout `hud_xam13604.h` : registres canoniques+1088 ; shaders courants `+12944` PS, `+12948` VS. Objets : conteneur ancien `102A0E0x` (VS `+592`, PS `+52`), microcode `+28/+0C` ; clé XXH3 vfetch=0 ; `hud_shaders.py` → `<clé>.spv/.cont`. Sortie `ReadResolved` (WaitIdle+buffer neuf, OK ~30 i/s) → `ngpu::HudComposite` (bilinéaire).

## Façade 6770 (reportée)

Adresses, tables, rampe d'affichage : `historique/ngpu_core.md`.

## Shaders

- Conteneur BE : `flags` (`102A1100` PS, `102A1101` VS), virtualSize, physicalSize, constantTableOffset (CTAB), definitionTableOffset, shaderOffset ; microcode `c+virtualSize+physicalOffset` ; ✗ loop/call. Jamais versionnés.
- Outils : `build_xenosrecomp.sh` (compile `xenosrecomp/`+dxc ; `CC=clang CXX=clang++`, sans `NDEBUG` : asserts = seule détection), `xenos_batch.py` (1 proc/shader → `dxc-linux -spirv`), `dash_shaders.py extract|translate|keys|missing` (⚠ `xxhsum`≤0.8.1), `hud_shaders.py`, `re/analyse_d3d.py shaders|familles|cf|api|who|extract`.
- Modifications vs amont (numéros = `xenosrecomp/ORIGIN.md`) : 0001 clé microcode (sans zstd) ; 0002 sans table constantes + cN/sN non nommés ; 0003-4 memexport (sous `XENOS_RECOMP_NGPU` ; partie Trials retirée 10/12) ; 0005 tfetch masqué 16 ; 0006 samplelevel VS + dédoublonnage ; 0007 texcoord8 ; 0008 en-têtes VS 13604 ; 0009 vfetch indexé ; 0010 boucles PS ; 0011 dashnui 64 registres, export non nommé sauté ; 0012 génériques : shader sauté non fatal, VS kill/interpolateurs ; 0013 décalage des fetchs 3D.
- 13604 : 258 conteneurs. ✗ VS à tfetch (sampler 19 ; XenosRecomp 0-15, noyau 16 fetch) ex `2F1495350021EBE2` (créé à l'exécution). Échecs : `<root>/shaders/<partie>-echecs.txt`.
- 6770 : 221 (UI 70 ✓ ; WMV 151 : 64 VS memexport ✗). 
- Recherche : `DASH_NGPU_SHADERS` / `DASH_HUD_SHADERS` sinon `<game_data_root>/shaders/{dash,hud}` (`dash_app_base.cpp`). Dossier absent : 1 ligne `[ngpu] ERREUR` ; incomplet : 1/shader. `DASH_NGPU_MISSING=d` écrit les conteneurs manquants → `dash_shaders.py missing`.
- Import AppImage (`xenondash_import.py --native-shaders`) : dash ← `dash.xex`, hud ← `$flash_xam.xex` (→`<root>/xam.xex`, rekey, `python3-cryptography`) ; partie en échec `ÉCHEC` sans interrompre. conteneurs de `dashnui.xex` (41) traduits avec `XENOS_RECOMP_NGPU=1` (sans : 0 squelette), les autres sans. `<partie>.stamp` = SHA XEX + binaire XenosRecomp + `SHADER_VERSION` (3) ; `--regen-shaders`. ~20 s. `usr/share/xenondash/gpu`=`native`. Outils : `XD_XENOSRECOMP`, `XD_XXHSUM`.

## Parité (lavapipe, `framecmp.py` vs oracle)

Oracle double les appuis : apparier par contenu. Bruit oracle/oracle 0,01 (13604), 1,84 (6770). Écart moyen /255, PSNR, px>32 : Welcome 2,44/33,5/0,49 % ; My Xbox 1,76/36,1/0,23 % ; Game Library 2,25/35,8/0,16 % ; Xbox LIVE 2,55. 6770 Games 3,40/32,8 (ancien backend 14,3). Cible <6 ✓. ~25 i/s (~54 dessins) vs oracle ~12. Écarts : rampe gamma approchée, ✗ MSAA (oracle 2x), filtrage dégradés. Mesures faites avant la variante `-xam`, non refaites.

## Limites / reste

- 2 devices Vulkan (plume + `vk_backend` SDL), copie CPU (`VkPresentPacked`) ; idem `ReadResolved` → swapchain plume sur fenêtre SDL.
- ⚠ volk masque les symboles du loader (crash `vkEnumerateInstanceExtensionProperties`) → en-tête de renommage force-inclus ; lien `libX11`, headers Vulkan 1.4.
- VTF : VS lisent fetch 16-19 (PM4 et D3D, 4/12) ; memexport D3D ✓ (fenêtres `COHER_DEST_BASE_n`, plage = c0 du VS, recopie après le dessin). PM4 (`Pm4Reg`) : chaque `CP_COHER_BASE` après un dessin exportant recopié (plusieurs flux → plusieurs plages, dessins internes entre), plage étendue à la fin du flux eA de même base (VS/PS). ✗ clip obliques, WMV (memexport → décodage logiciel), MSAA, textures 565/1555/16, vertex 10_11_11/2_10_10_10, `SetStreamSource+SetIndices` 6770, cibles offscreen non exercées, 17559, `LoadPipelineCache` Dashboard, comparaison hors hub.
- Skate : `games/45410813/native/{front,null_gpu}.cpp`, `StaticShaderProvider` 348 ; unifier tables d'adresses ; gamma non mesuré ; rejeu `.sk1c` ✗.
- `TrackEdram` : passes 800x320 (base 0x5A0, `RB_DEPTHCONTROL …734`) effaçaient 200 tuiles de la surface principale (1280x720 MSAA 2x, tuile 80x8, 16 colonnes) (Tuner).
- Front inconnu → front neutre (front périmé = écran noir). Relecture : `COPY_SOURCE` + `vkCmdCopyImageToBuffer` + fence ; 0,63 ms moyen, 34,8 ms la 1re ; échelle ≠ 1 refusée.
- Ombre PS par XDK : 5632/6132 = 12684, 20158 = 12868, 17559/21256 = 13068 ; fence 17559/21256 = 11024/11036.

## Build / test / diag

```
tools/build_xenosrecomp.sh
python3 -I tools/dash_shaders.py extract <dash.pe> work/bins13604 && python3 -I tools/dash_shaders.py translate work/bins13604 work/shaders13604_keys
DASH_NGPU_SHADERS=work/shaders13604_keys dashboards/2.0.13604.0/out/build/linux-amd64-relwithdebinfo/dash --game_data_root=<assets>
python3 -I tools/d3d_match.py analyze dashboards/2.0.13604.0/assets/dash.xex | head    # supported: true
cmake -S ngpu_core -B <tmp> -G Ninja && ninja -C <tmp>                                     # noyau seul, CXX=clang++
python3 tools/framecmp.py --noise o1.png o2.png natif.png
dashboards/2.0.13604.0/e2e_natif.sh [s] [display]
native_gpu/tools/run_headless_native.sh <display> <s> <nom>                                # DASH_BIN=oracle
```
- ⚠ runtime ≠ `librexgpu-xenos.so` copié → oracle plante au boot.
- Diag : `DASH_NGPU_{DRAWINFO=img, DRAWRANGE=a:b, DRAWSKIP=a:b, REGVARY=img, REGDUMP=img, DUMP=img:f.ppm, DUMPRES, STATS=1, EVLOG, GAMMA, PIXLOG, TEXPIX, POINT=1, NODRAW=1, UPMAX=N, NUIDUMP, NUIREADBACK=0, GPUCALLBACKS=0}`. `DASH_NGPU_PIXLOG=img:x,y`. `DASH_NGPU_OBSERVE=N`+xenos (oracle dessine N premiers) vs `UPMAX` → 1er dessin divergent. `DASH_NGPU_DIAG=1` → `[ngpu-diag]` (fps, temps/600 img, boucle HUD, détail de la présentation : conversion, acquire, soumission, queuepresent, barrière, waitidle). `DASH_NGPU_PRESENT_NOIDLE=1` : présentation sans `vkQueueWaitIdle` (essai). `DASH_NGPU_NUIDEFER=0` : relectures des copies de dashnui synchrones (ancien chemin). `DASH_NGPU_NUIFMT=1` : paires de formats des copies de dashnui (`[nui-fmt]`). `DASH_NGPU_PM4HASH=1` : textures du frontal PM4 comparées par empreinte à chaque dessin (ancien chemin). Anciens chemins (dashnui) : `DASH_NGPU_PM4INPLACE=0` (nouvelle image à chaque réécriture), `DASH_NGPU_ALIASGPU=0` (alias couleur → profondeur par le processeur ; sinon `shaders/alias_depth.comp`, régénéré par `tools/compile_alias_shader.sh`), `DASH_NGPU_WBFAST=0` (conversion des copies pixel par pixel), `DASH_NGPU_FLUSHEXACT=0` (bornes de 16 o/pixel). Contrôles : `DASH_NGPU_WBCHECK=1` (chemins rapides vs généraux, `[wbcheck]`), `DASH_NGPU_FLUSHWHY=1` (`[flushwhy]`), `DASH_NGPU_PM4KEEP=1` (+`_LOG`, essai ✗).

Docs anciennes : `git show edeedcf:docs/{ngpu_core,rendu_natif}.md`.
