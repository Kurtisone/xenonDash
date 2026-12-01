# Archive : ngpu_core.md (récit et correctifs datés)

> Archive, ne pas lire sauf besoin. L'état courant est dans `docs/ngpu_core.md`.

## 3. Façade 6770 (`native_gpu/src/front6770.cpp`)

D3D 2.0.5526 ; bibliothèque D3D de `0x92120000` à `~0x925D0000`. Un seul périphérique, `0x40001780` (tas, ~21 Ko). L'ombre du périphérique 6770 est celle de Skate (`BuildShadow` copie les 13 Ko).

| Adresse | Fonction |
|---|---|
| `9212EE10` / `9212ED00` | CreateVertexShader / CreatePixelShader (conteneur `102A110x` de `.rdata`) |
| `9212E7E8` / `9212E4E8` | SetVertexShader / SetPixelShader (**inversés** par rapport à l'intuition) |
| `9212EB48` (`9212EA58`) / `9212EA00` | CreateVertexDeclaration / SetVertexDeclaration ; élément de 12 o `{u16 flux, u16 décalage, u32 type (format GPU, 6 bits bas : 0x25 = 32_32_FLOAT, 0x26 = 32x4, 0x39 = 32x3, 0x06 = 8888), u8 méthode, u8 usage, u8 indice}` |
| `9212E2D8` / `9212E3C0` | Set(Vertex/Pixel)ShaderConstantF (dev, registre, données BE, nb float4) |
| `92123F20` | SetTexture (dev, étage, texture) ; fetch constant de 6 mots à `+28` de l'objet |
| `925CCB68` / `925CD0E0` / `925CC6B8` + `925CCB58` | DrawVerticesUP / DrawIndexedVerticesUP (`925CCBB0`) / BeginVertices + EndVertices ; primitives vues : 5 (fan), 8 (rect list), 13 (quad list), développées en triangles |
| `92128AF0` | Clear (dev, nbRects, rects, flags, ARGB, z, stencil) -> `921289C8` -> quad plein cadre `92127880` ; ordre par image : Clear, dessins, Swap |
| `92121EE8` | Swap : `Resolve` vers un tampon fictif (`0x1F000000`) + `EndFrame` + présentation ; appelle `921350A0` (une fois par image, **pas** le dessin) puis `92121950` -> `VdSwap` |
| `92128D20` | Resolve (non appelée sur l'écran Games au repos) |
| `*(dev+10896)` | bloc de retour GPU (+0 identifiant = `dev+10908`, +4 second mot, +60 pointeur de lecture) ; attentes `9212A418`, `92129788`, `921296F0` ; `92121210(dev)` = vblank (compteur `dev+16532`), appelé par le gestionnaire `921299F0` |
| `92138C50`, `92138FF0`, `92139D88` | émetteurs PM4 de groupes de registres depuis le cache du périphérique (`dev+10368/10444/10528/10548`, `RB_BLENDCONTROL0 = +10552`, `RB_COLOR_MASK = +10460`) |

Cause racine des écarts, à garder :
1. **Adresse des textures de la région E** (`>= 0xE0000000`, pages de 4 Ko) : le runtime décale la mémoire de **+0x1000** ; lire `physical_membase + (base & 0x1FFFFFFF) + 0x1000` (`PhysAddr()` dans `guest_tex.h`, et aux fetch constants de l'ombre dans `front6770.cpp` / `front_profile.cpp`). Sans cela on lit la page voisine (dégradés 128x1 d'un autre dessin, couches dupliquées).
2. Les lignes verticales, arcs et calques fantômes de l'ancien backend venaient de la lecture des fetch constants dans l'**objet D3DTexture**, sans l'état d'échantillonnage (clamp, filtres) que `SetTexture`/`SetSamplerState` fusionnent dans l'**ombre** ; le noyau n'est pas en cause.
3. Le microcode du VS du conteneur a des `vfetch` au format 0 (D3D les complète) : la façade copie le VS et recrit les `vfetch` d'après la déclaration (fente 0, format, décalage, pas ; mini-fetch et `exp_adjust` retirés), une copie par (VS, déclaration, pas) ; éléments absents : swizzle « constantes seulement ».
4. Les registres d'état sont valides **avant** le `Swap` d'origine : résoudre d'abord, puis laisser le `Swap` s'exécuter.
5. **Rampe d'affichage** : le D3D règle l'écran en BT.709 (`VdGetCurrentDisplayGamma`) et écrit une rampe PWL dans `DC_LUT_*` (tampon de commandes, non lu). Approximation par puissance **1,16** (`DASH_NGPU_GAMMA`, 1 = aucune) ; mesure 1,10 -> 4,7 ; 1,16 -> 2,4 ; 1,24 -> 4,8 (/255).
6. Alpha test : les PS XenosRecomp portent la spécialisation `1<<1` (`clip(a - g_AlphaThreshold)`, `SharedConstants+272`), non branchée (RB_COLORCONTROL `0x87000007`, test désactivé).

Registres d'état lus dans le cache (6770) : `0x2100+i` à `dev+10444+4i` (masque `0x2104`, alpha ref `0x210E`, viewport `0x210F-0x2114`), `0x2200+i` à `dev+10548+4i` (profondeur `0x2200`, blend `0x2201`, couleur `0x2202`, cull `0x2205`, VTE `0x2206`, mode `0x2208`).

