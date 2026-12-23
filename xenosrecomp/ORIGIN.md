# xenosrecomp : origine

Amont `hedge-dev/XenosRecomp` `990d03b`, MIT (`LICENSE.md`, `README.md` d'origine). Intégré le 2026-12-02 : sources corrigées directement ici (✗ série de patches ; ancienne série : `git show adc4177:patches/xenosrecomp/<f>`, en-têtes = causes et mesures).
Dépendances : sous-modules `thirdparty/{dxc-bin,fmt,smol-v,xxHash,zstd}` aux commits de l'amont. Build : `tools/build_xenosrecomp.sh` → `build/` (ignoré).

| n° | origine | changement |
|---|---|---|
| 0001 | Skate1Native (GPL-3.0) | clé = hachage microcode, SPIR-V sans zstd, normales demi-flottantes, registres non nommés |
| 0002 | XenonDash | shaders sans table de constantes, échantillonneurs non nommés |
| 0003 | XenonDash, écrit pour le fork Trials ReVolution (`tools/native/xenosrecomp.patch`, 473/473 lignes `git blame` Kurtisone) | memexport, LOD texture, branche else, cube, pixels invités |
| 0004 | XenonDash | 0003 derrière `XENOS_RECOMP_TRIALS` (variable supprimée depuis) ; partie propre à Trials (LOD, `texBias`, échelle d'exposant, cube `yxzz`, pixels invités, i16/i17) retirée le 2026-12-10 (Trials refusé ; SPIR-V identique sur 221 shaders × 2 modes) ; memexport/Denorm/SetpInv/oPos conservés sous `XENOS_RECOMP_NGPU` |
| 0005 | XenonDash | indice tfetch masqué à 16 échantillonneurs |
| 0006 | XenonDash | `SampleLevel` en VS, entrées dédoublonnées |
| 0007 | XenonDash | locations TexCoord 8+ |
| 0008 | XenonDash | en-têtes VS 13604 : listes compactées, fetch non déclarées, textures 1D |
| 0009 | XenonDash | vfetch indexé (palettes d'os) |
| 0010 | XenonDash | constantes de boucle PS i16..31 |
| 0011 | XenonDash | 64 registres, exports mémoire sans nom omis (dashnui) |
| 0012 | XenonDash | shader invalide/refusé DXC écarté, VS kill, interpolants Normal+, booléens sans nom |
| 0013 | XenonDash | décalage en texels des fetchs 3D (`tfetch3D(…, offset)`) : couches des 2D empilées (dashnui) |
| 0014 | XenonDash | `memExport` : élément 16 bits écrit seul si `__HLSL_ENABLE_16_BIT` (lecture-modification-écriture du mot = course entre invocations voisines) |
| 0015 | XenonDash, from Trials fork `a071b7c` (`tools/native/xenosrecomp.patch`, Kurtisone only) | constant w/o table entry addressed by a0/aL → `xr_crel(reg + a0)` (SDK const_0/const_1 slot rule) instead of fixed `xr_cN`; SPIR-V changed: Fusion 4/118 (skinning `8BDC89F9` `4818015D` `58D48073`, `3743B184`), KA 0/793, Skate 0/142, Dash 13604 0/247 (default and NGPU) |
| 0016 | XenonDash | location 22 = Position 4 (11 VS de Trials Fusion refusés par dxc : signature partiellement localisée) ; avertissement `sans location` à l'écriture d'une entrée absente de la table |
| 0017 | XenonDash, LOD part of the Trials fork `tools/native/xenosrecomp.patch` (removed in 0004) | under `XENOS_RECOMP_NGPU`: `setTexLOD` (`SetTextureLod`) → `texLod = rN.c;`, 2D `tfetch` with `useRegLod` and not `useCompLod` → `tfetch2DLod(…, texLod, denorm)` (`SampleLevel`, texels of the level read, level ≥ level count → 0); instruction `lodBias` (1/16 level) added to `texLod`; fetch-constant bias left to the host sampler (`mipLODBias`) |
| 0018 | XenonDash, reference `runtime/src/graphics/pipeline/shader/interpreter.cpp` | co-issued pair: scalar half read registers already written by the vector half → vector result held in `xeV`; `cexec`/`cexec_pred_clean` (+ `_end`) ignored their boolean → `if ((g_Booleans & bit) …)` (PS b0 = address 128 = bit 16, 16 booleans per stage); predicated loop end = `if (!p0) break;`; `a0` index only on the operand marked relative, named arrays included; empty write mask: `kill*` compares 4 lanes, `maxa` reads `.w` (dxc refused `(r1.x).w`); `setp_*_push` predicate from `.w`; malformed container (constant table, vertex elements, sizes) rejected, zero sizes no longer loop forever; unwritable output → exit 1, no truncated file nor poisoned cache. SPIR-V changed: Dash 13604 + modules 46/466 (both modes) = 14 co-issue, 6 relative arrays, 5 `cexec` (avatar lighting: shadow factor overwritten by 1.0), 2 loop breaks (dashnui), 20 same meaning (masks written without the lanes set to 1.0). Tests: `tools/tests/test_xenosrecomp_microcode.py` |
| 0019 | XenonDash, reference `spirv_translator_fetch.cpp` (`kRoundingOffset`) | `XENOS_RECOMP_NGPU`: fetches in texel coordinates (`tfetch{1D,2D,3D}Denorm`, `tfetch2DLod`) + 1.5/1024 texel: an integer coordinate sits on a texel edge, normalized then rescaled by the sampler it read the previous texel (RADV, x/40: columns 7 14 19 23 28 33 38; y/60: row 59) |
| 0020 | XenonDash | vertex shader samplers (fetch constants 16-19) always read their own table, no longer only under `XENOS_RECOMP_NGPU`; also without a constant table (`sv0`-`sv3`, by hardware index): generic D3D games sampled the pixel shader slot 0-3 (KA avatars: per-bone color texture → flat white). VS bodies changed: KA 257/2607, dash.xex 0/96, dashnui.xex 0/8 |
| 0021 | XenonDash | `SPEC_CONSTANT_BYTE_NORMAL` (bit 6): normals/tangents fetched as unsigned integer bytes (`k_8_8_8_8`, num_format 1, UE3) reach `tfetchR11G11B10` as 0..255, w kept (binormal sign); set by `ngpu_core` from the live vfetch. Before: read as 0..1 → every UE3 normal = (-1 -1 -1) (KA: dark balls, white frames) |
| 0022 | XenonDash | a vfetch is a vertex input only if its index is `r0.x` as set by the hardware (`ngpu_core/src/vertex_index.h`, shared with the renderer): another register, another `r0` component (UE3 instanced foliage: `r0.w` = index / vertices per mesh, `r0.z` = remainder) or a rewritten `r0.x` → `xeIndexedVertexFetch`, now all vertex formats, sign/integer/exponent and patched swizzle; `SV_VertexID` declared for those shaders without `XENOS_RECOMP_NGPU` too. Before: only another register → every vertex took another instance's matrix (KA: black fans over the river; ~160 of 2330 VS concerned) |
