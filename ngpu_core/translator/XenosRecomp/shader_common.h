#ifndef SHADER_COMMON_H_INCLUDED
#define SHADER_COMMON_H_INCLUDED

#define SPEC_CONSTANT_R11G11B10_NORMAL  (1 << 0)
#define SPEC_CONSTANT_ALPHA_TEST        (1 << 1)
// Normals, tangents and binormals fetched as half floats (raw 16-bit values).
#define SPEC_CONSTANT_HALF_NORMAL       (1 << 5)
// Same, fetched as integer bytes (0 to 255, not normalized): the shader scales them itself (Unreal Engine 3: * 1/127.5 - 1).
#define SPEC_CONSTANT_BYTE_NORMAL       (1 << 6)
// RB_COLORCONTROL.alpha_to_mask_enable : le pixel shader rejette d'apres son alpha et la position (xeAlphaToMask).
#define SPEC_CONSTANT_ALPHA_TO_MASK     (1 << 7)
// Bits 8..13: user clip planes (PA_CL_UCP_0..5) the vertex shader turns into clip distances (host: ngpu_core DrawCall::clip_mask).
#define SPEC_CONSTANT_CLIP_PLANES_SHIFT 8
// Bits 16..18, read with SPEC_CONSTANT_ALPHA_TEST: the guest compare function (RB_COLORCONTROL bits 0-2). Bit 0 passes alpha < reference,
// bit 1 alpha == reference, bit 2 alpha > reference (0 never, 4 greater, 6 greater or equal).
#define SPEC_CONSTANT_ALPHA_FUNC_SHIFT  16

// -------------------------------------------------------------------------------------------------------------------------------------
// Contrat traducteur <-> rendu (ngpu_core). Cette partie est lue par le traducteur (C++), par le rendu (ngpu_core/src/renderer.cpp,
// static_assert sur chaque champ) et par le HLSL produit : un decalage, un bit ou un emplacement ne s'ecrit qu'ici.
// -------------------------------------------------------------------------------------------------------------------------------------

// SharedConstants : decalages en octets.
#define XE_SC_TEXTURE2D_INDICES      0      // 16 registres d'echantillonneur
#define XE_SC_TEXTURE3D_INDICES      64
#define XE_SC_TEXTURECUBE_INDICES    128
#define XE_SC_SAMPLER_INDICES        192
#define XE_SC_BOOLEANS               256
#define XE_SC_SWAPPED_TEXCOORDS      260
#define XE_SC_HALF_PIXEL_OFFSET      264
#define XE_SC_ALPHA_THRESHOLD        272
#define XE_SC_PIXEL_SCALE            276
#define XE_SC_INDEXED_FETCHES        288    // table de xeIndexedVertexFetch
#define XE_SC_PIXEL_LOOPS            1312   // i16..i31
#define XE_SC_EXPORT_MEMORY          1376
#define XE_SC_EXPORT_REGIONS         1392
#define XE_SC_SCREEN_MUL             1520
#define XE_SC_SCREEN_ADD             1536
#define XE_SC_RAW_FETCHES            1552   // table de xeRawVertexFetch
#define XE_SC_VERTEX_BASE            3088   // {base, listes de rectangles}
#define XE_SC_VS_TEXTURE_INDICES     3104   // 2D, 3D, cube : 4 registres chacun
#define XE_SC_VS_SAMPLER_INDICES     3152
#define XE_SC_VERTEX_LOOPS           3168   // i0..i15
#define XE_SC_CLIP_PLANES            3232
#define XE_SC_TEXEL_SCALE            3328
#define XE_SC_BOOLEAN_WORDS          3344
#define XE_SC_COLOR_SCALE            3376
#define XE_SC_POINT_PARAMETERS       3392
#define XE_SC_PRIMITIVE_CLASS        3408
#define XE_SC_VERTEX_KILL_AND        3412
#define XE_SC_ALPHA_TO_MASK_OFFSETS  3416

#define XE_INDEXED_FETCH_COUNT       32
#define XE_INDEXED_FETCH_SIZE        32     // octets par entree
#define XE_RAW_FETCH_COUNT           96
#define XE_RAW_FETCH_SIZE            16
#define XE_EXPORT_REGION_COUNT       8

// Indice de descripteur ecrit par le rendu : bits 0-14 = place dans le tas, bits 15-18 = composantes lues signees rangees decalees de
// 128 (texture au signe melange, octets), bits 19-22 = composantes lues non signees biaisees (TextureSign 2 : 2x - 1), bit 27 = texture
// a l'echelle de rendu, bits 28-31 = composantes lues (apres permutation) de signe gamma (TextureSign 3 de la fetch constant),
// bits 23-26 = composantes lues a remettre sur la courbe gamma (copie hote lineaire d'une cible 8_8_8_8_GAMMA lue sans ce signe).
#define XE_HEAP_SLOT_MASK            0x7FFFu
#define XE_SIGNED_COMPONENTS_SHIFT   15
#define XE_BIASED_COMPONENTS_SHIFT   19
#define XE_ENCODED_COMPONENTS_SHIFT  23
#define XE_RENDER_SCALED             0x08000000u
#define XE_GAMMA_COMPONENTS_SHIFT    28
#define XE_HEAP_INDEX(index)         ((index) & XE_HEAP_SLOT_MASK)
// Tous les bits de composantes (les quatre champs de 4 bits). Litteral : une expression de decalages change le SPIR-V de dxc.
#define XE_COMPONENT_BITS            0xF7FF8000u

// Entrees de sommets : X(usage D3D9, indice, location SPIR-V). Une paire absente : dxc refuse la signature du shader.
// TexCoord 8+ : VS skinnes du Dashboard 13604 ; Position 2/3 : Kinect Adventures! ; Position 4-7 : Trials Fusion ;
// TessFactor 0 : avatars de BiometricSetup.xex (ORIGIN.md).
#define XE_VERTEX_USAGE_LOCATIONS(X) \
    X(0, 0, 0) X(3, 0, 1) X(6, 0, 2) X(7, 0, 3) X(5, 0, 4) X(5, 1, 5) X(5, 2, 6) X(5, 3, 7) \
    X(10, 0, 8) X(2, 0, 9) X(1, 0, 10) X(10, 1, 11) X(5, 4, 12) X(5, 5, 13) X(5, 6, 14) X(5, 7, 15) X(0, 1, 15) \
    X(5, 8, 16) X(5, 9, 17) X(5, 10, 18) X(5, 11, 19) X(0, 2, 20) X(0, 3, 21) \
    X(0, 4, 22) X(8, 0, 23) X(0, 5, 24) X(0, 6, 25) X(0, 7, 26)

#ifdef UNLEASHED_RECOMP
    #define SPEC_CONSTANT_BICUBIC_GI_FILTER (1 << 2)
    #define SPEC_CONSTANT_ALPHA_TO_COVERAGE (1 << 3)
    #define SPEC_CONSTANT_REVERSE_Z         (1 << 4)
#endif

#if !defined(__cplusplus) || defined(__INTELLISENSE__)

#define FLT_MIN asfloat(0xff7fffff)
#define FLT_MAX asfloat(0x7f7fffff)

// Le LOD implicite (Sample) n'est légal qu'en fragment/compute : un vertex shader doit passer par
// SampleLevel. Le recompilateur définit XENOS_VERTEX_SHADER pour les VS (VS du Dashboard 13604
// échantillonnant via tfetch2D, mesuré le 2026-11-21).
#ifdef XENOS_VERTEX_SHADER
#define XENOS_SAMPLE(texture, sampler, coord) (texture).SampleLevel(sampler, coord, 0.0)
#else
#define XENOS_SAMPLE(texture, sampler, coord) (texture).Sample(sampler, coord)
#endif

#ifdef __spirv__

struct PushConstants
{
    uint64_t VertexShaderConstants;
    uint64_t PixelShaderConstants;
    uint64_t SharedConstants;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> g_PushConstants;

#define g_Booleans                 vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + XE_SC_BOOLEANS)
#define g_SwappedTexcoords         vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + XE_SC_SWAPPED_TEXCOORDS)
#define g_HalfPixelOffset          vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + XE_SC_HALF_PIXEL_OFFSET)
#define g_AlphaThreshold           vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + XE_SC_ALPHA_THRESHOLD)
// Pixel hote -> pixel invite (1 / echelle de rendu de la cible) : la position du pixel lue par un PS (param_gen) reste celle de la console.
#define g_PixelScale               vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + XE_SC_PIXEL_SCALE)
// Transformation de position de tout VS (1, 1, 1 / 0 par defaut ; sommets en coordonnees de fenetre quand PA_CL_VTE_CNTL coupe l'echelle du
// viewport). Meme sans XENOS_RECOMP_NGPU : l'editeur d'avatar compose ses vignettes attenuees ainsi.
#define g_ScreenMul                vk::RawBufferLoad<float3>(g_PushConstants.SharedConstants + XE_SC_SCREEN_MUL)
#define g_ScreenAdd                vk::RawBufferLoad<float3>(g_PushConstants.SharedConstants + XE_SC_SCREEN_ADD)
// Les 256 booleens de la console (8 mots, vertex puis pixel).
#define xeBooleanWord(word)        vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + XE_SC_BOOLEAN_WORDS + (word) * 4)
// 2^color_exp_bias des 4 cibles (RB_COLOR_INFO) : multiplie la couleur ecrite par le pixel shader.
#define g_ColorScale               vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + XE_SC_COLOR_SCALE)
// Points : x diametre constant, y pixels hote par pixel invite, z / w diametres minimal et maximal (PA_SU_POINT_SIZE / MINMAX).
#define g_PointParameters          vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + XE_SC_POINT_PARAMETERS)
// 0 triangles, 1 points, 2 lignes (param_gen).
#define g_PrimitiveClass           vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + XE_SC_PRIMITIVE_CLASS)
// PA_CL_CLIP_CNTL.vtx_kill_or nul : la primitive n'est supprimee que si tous ses sommets le sont.
#define g_VertexKillAnd            vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + XE_SC_VERTEX_KILL_AND)
// RB_COLORCONTROL bits 24-31 : les 4 decalages de seuil de l'alpha-to-mask (2 bits par pixel d'un carre 2x2).
#define g_AlphaToMaskOffsets       vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + XE_SC_ALPHA_TO_MASK_OFFSETS)
#ifdef XENOS_NGPU_EXT
// Rendu natif des Dashboards (ngpu_core SharedConstants) : apres la table de boucles PS (1312 + 64). Transformation de
// position : plus bas, dans tous les modes.
#define g_ExportMemory             vk::RawBufferLoad<uint64_t>(g_PushConstants.SharedConstants + XE_SC_EXPORT_MEMORY)
#define g_ExportRegions            (g_PushConstants.SharedConstants + XE_SC_EXPORT_REGIONS)
#define EXPORT_REGION_COUNT        XE_EXPORT_REGION_COUNT
// + 1552 : table des fetch constantes de sommets (xeRawVertexFetch), 96 x 16 octets.
// Texels hote par texel invite des textures marquees XE_RENDER_SCALED (resolutions a l'echelle de rendu) : coordonnees en texels.
#define g_TexelScale               vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + XE_SC_TEXEL_SCALE)
#endif

[[vk::constant_id(0)]] const uint g_SpecConstants = 0;

#define g_SpecConstants() g_SpecConstants

// Plans de coupe utilisateur (espace de coupe, comme le Xenos : sur la position exportee par le shader, avant g_ScreenMul et le demi-pixel).
// SharedConstants + 3232 : 6 plans float4. Un plan absent du masque donne une distance constante positive, que le pilote elimine.
void xeClipDistances(float4 position, out float4 distances0, out float2 distances1)
{
    uint mask = g_SpecConstants >> SPEC_CONSTANT_CLIP_PLANES_SHIFT;
    float distances[6] = { 1.0, 1.0, 1.0, 1.0, 1.0, 1.0 };
    [unroll] for (uint i = 0; i < 6; ++i)
        if (mask & (1u << i))
            distances[i] = dot(position, vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + XE_SC_CLIP_PLANES + i * 16));
    distances0 = float4(distances[0], distances[1], distances[2], distances[3]);
    distances1 = float2(distances[4], distances[5]);
}

#else

#define DEFINE_SHARED_CONSTANTS() \
    uint g_Booleans : packoffset(c16.x); \
    uint g_SwappedTexcoords : packoffset(c16.y); \
    float2 g_HalfPixelOffset : packoffset(c16.z); \
    float g_AlphaThreshold : packoffset(c17.x); \
    float2 g_PixelScale : packoffset(c17.y);

#define xeBooleanWord(word) 0u
#define g_ColorScale float4(1.0, 1.0, 1.0, 1.0)
#define g_PrimitiveClass 0u
#define g_AlphaToMaskOffsets 0u

uint g_SpecConstants();

#endif

void xeAlphaTest(float alpha, float reference)
{
    uint func = g_SpecConstants() >> SPEC_CONSTANT_ALPHA_FUNC_SHIFT;
    bool pass = ((func & 1) != 0 && alpha < reference) || ((func & 2) != 0 && alpha == reference) || ((func & 4) != 0 && alpha > reference);
    clip(pass ? 1 : -1);
}

// Alpha-to-mask d'une surface a 1 echantillon : seuil 1 - decalage / 4, decalage du pixel (x, y) du carre 2x2 lu au rang 2x + y.
// `?` la formule du seuil n'a pas de source lue mot pour mot ; les champs du registre en ont une.
void xeAlphaToMask(float alpha, float2 position)
{
    uint2 pixel = uint2(position) & 1u;
    uint offset = (g_AlphaToMaskOffsets >> (2u * (pixel.x * 2u + pixel.y))) & 3u;
    clip(alpha >= 1.0 - float(offset) * 0.25 ? 1 : -1);
}

#ifndef XENOS_VERTEX_SHADER
#ifdef __spirv__
[[vk::ext_builtin_input(/* PointCoord */ 16)]] static const float2 xePointCoord;
#endif

// Registre param_gen : position du pixel (signe de x : face arriere) ; bit de signe de y : point, avec ses coordonnees en zw ;
// bit de signe de z : ligne.
float4 xeParamGen(float2 position, float face)
{
#ifdef __spirv__
    if (g_PrimitiveClass == 1u)
        return float4(position.x, asfloat(asuint(abs(position.y)) | 0x80000000u), saturate(xePointCoord));
    if (g_PrimitiveClass == 2u)
        return float4(position.x, position.y, asfloat(0x80000000u), 0.0);
#endif
    return float4(position.x * face, position.y, 0.0, 0.0);
}
#else
#ifdef __spirv__
// Sortie PointSize de tout VS (DXC n'accepte pas ce builtin sur un parametre, et ignore la semantique PSIZE).
[[vk::ext_builtin_output(/* PointSize */ 1)]] static float xePointSizeOutput;

// Diametre du point en pixels hote : taille exportee par le shader (oPts.x), bornee, sinon celle du registre.
float xePointSize(float exported)
{
    float4 parameters = g_PointParameters;
    return (exported > 0.0 ? clamp(exported, parameters.z, parameters.w) : parameters.x) * parameters.y;
}
#endif
#endif

Texture2D<float4> g_Texture2DDescriptorHeap[] : register(t0, space0);
Texture3D<float4> g_Texture3DDescriptorHeap[] : register(t0, space1);
TextureCube<float4> g_TextureCubeDescriptorHeap[] : register(t0, space2);
SamplerState g_SamplerDescriptorHeap[] : register(s0, space3);

// Signe gamma d'un indice de descripteur (contrat en tete) : l'octet suit la courbe du Xenos, lineaire par morceaux (ni sRGB ni
// puissance 2,2 : deux fois plus claire que le sRGB dans le noir), et le shader recoit la valeur lineaire. Appliquee apres filtrage.

[noinline]  // une copie par echantillonnage sinon : traduction plus longue, meme resultat
float4 xeGammaToLinear(uint index, float4 value)
{
    uint components = index >> XE_GAMMA_COMPONENTS_SHIFT;
    if ((index & XE_COMPONENT_BITS) == 0)
        return value;
    value = select(((index >> XE_BIASED_COMPONENTS_SHIFT).xxxx & uint4(1, 2, 4, 8)) != 0, value * 2.0 - 1.0, value);
    value = select(((index >> XE_SIGNED_COMPONENTS_SHIFT).xxxx & uint4(1, 2, 4, 8)) != 0, max((value * 255.0 - 128.0) / 127.0, -1.0), value);
    float4 gamma = saturate(value) * 255.0;
    float4 slope = select(gamma >= 96.0, select(gamma >= 192.0, 8.0, 4.0), select(gamma >= 64.0, 2.0, 1.0));
    float4 start = select(gamma >= 96.0, select(gamma >= 192.0, -1024.0, -256.0), select(gamma >= 64.0, -64.0, 0.0));
    float4 l = gamma * slope + start;
    l = (l + floor(l * slope / 1024.0)) / 1023.0;
    value = select((components.xxxx & uint4(1, 2, 4, 8)) != 0, l, value);
    // Inverse de la courbe : la console lit les octets gamma d'une cible resolue, l'hote garde la valeur lineaire.
    float4 x = saturate(value) * 1023.0;
    float4 scale = select(x >= 128.0, select(x >= 512.0, 0.125, 0.25), select(x >= 64.0, 0.5, 1.0));
    float4 offset = select(x >= 128.0, select(x >= 512.0, 128.0, 64.0), select(x >= 64.0, 32.0, 0.0));
    return select(((index >> XE_ENCODED_COMPONENTS_SHIFT).xxxx & uint4(1, 2, 4, 8)) != 0, (x * scale + offset) / 255.0, value);
}

uint2 getTexture2DDimensions(Texture2D<float4> texture)
{
    uint2 dimensions;
    texture.GetDimensions(dimensions.x, dimensions.y);
    return dimensions;
}

// EDRAM colour formats hold no NaN (written as 0): kept in a host float target, one bad pixel spreads through the blurs (black squares, Trials HD).
float4 xeStoreColor(float4 value)
{
    return select(isnan(value), float4(0.0, 0.0, 0.0, 0.0), value);
}

float4 tfetch2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    return xeGammaToLinear(resourceDescriptorIndex, XENOS_SAMPLE(texture, g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord + offset / getTexture2DDimensions(texture)));
}

// Texture 1D : une 2D d'une rangée (tfetch2D, comme avant) ; plus large qu'une image hôte, le rendu natif la replie en
// plusieurs rangées contiguës (largeur = rangée * rangées) : texel u * largeur + décalage, sans filtrage, borné.
float4 tfetch1D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    uint2 dimensions = getTexture2DDimensions(texture);
    if (dimensions.y <= 1)
        return tfetch2D(resourceDescriptorIndex, samplerDescriptorIndex, texCoord, offset);
    int width = int(dimensions.x * dimensions.y);
    int texel = clamp(int(floor(texCoord.x * float(width) + offset.x)), 0, width - 1);
    return xeGammaToLinear(resourceDescriptorIndex, texture.Load(int3(texel % int(dimensions.x), texel / int(dimensions.x), 0)));
}

#ifdef XENOS_NGPU_EXT
// Coordonnees en texels (UnnormalizedTextureCoords du fetch) : 1D (repliee ou non), 2D, 3D.
// Une coordonnee entiere tombe sur le bord entre deux texels : une fois normalisee puis remise a l'echelle par l'echantillonneur elle peut passer
// sous l'entier (AMD : 7 / 40) et lire le texel precedent. Le Xenos lit le bon : meme decalage que le traducteur de reference
// (runtime/src/graphics/pipeline/shader/spirv_translator_fetch.cpp, kRoundingOffset).
static const float XE_TEXEL_ROUNDING = 1.5 / 1024.0;

// Taille d'une texture en texels invites : les coordonnees en texels du shader (dont la position du pixel) sont celles de la console.
float2 xeGuestDimensions(uint resourceDescriptorIndex, float2 dimensions)
{
    return (resourceDescriptorIndex & XE_RENDER_SCALED) != 0 ? dimensions / g_TexelScale : dimensions;
}

float4 tfetch2DDenorm(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    return xeGammaToLinear(resourceDescriptorIndex, XENOS_SAMPLE(texture, g_SamplerDescriptorHeap[samplerDescriptorIndex], (texCoord + offset + XE_TEXEL_ROUNDING) / xeGuestDimensions(resourceDescriptorIndex, getTexture2DDimensions(texture))));
}

// Niveau choisi par le shader (setTexLOD) ; coordonnees en texels (`denormalized`) ou normalisees. Un niveau au-dela du dernier lit zero
// (les images d'amorce de la table de pages de Trials Fusion lisent le niveau 8 de 8 pour repartir d'un niveau vide).
float4 tfetch2DLod(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float lod, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    uint width, height, levels;
    texture.GetDimensions(0, width, height, levels);
    if (uint(max(lod, 0.0)) >= levels)
        return 0.0;
    texture.GetDimensions(uint(max(lod, 0.0)), width, height, levels);
    float2 dimensions = xeGuestDimensions(resourceDescriptorIndex, float2(width, height));
    float2 uv = denormalized ? (texCoord + offset + XE_TEXEL_ROUNDING) / dimensions : texCoord + offset / dimensions;
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleLevel(g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, lod));
}

// Coordonnee normalisee d'un fetch 2D (decalage en texels compris).
float2 xeTexCoord2D(Texture2D<float4> texture, uint resourceDescriptorIndex, float2 texCoord, float2 offset, bool denormalized)
{
    float2 dimensions = xeGuestDimensions(resourceDescriptorIndex, getTexture2DDimensions(texture));
    return denormalized ? (texCoord + offset + XE_TEXEL_ROUNDING) / dimensions : texCoord + offset / dimensions;
}

// Niveau donne par l'instruction seule (sans derivees) : borne par la texture, contrairement a tfetch2DLod.
float4 tfetch2DLevel(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float lod, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float2 uv = xeTexCoord2D(texture, resourceDescriptorIndex, texCoord, offset, denormalized);
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleLevel(g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, lod));
}

// Filtre point impose par l'instruction : centre du texel du niveau 0 (meme resultat que le point, quel que soit l'echantillonneur).
float4 tfetch2DPoint(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float2 uv = xeTexCoord2D(texture, resourceDescriptorIndex, texCoord, offset, denormalized);
    float2 size = getTexture2DDimensions(texture);
    float2 centre = (floor(uv * size + XE_TEXEL_ROUNDING) + 0.5) / size;
#ifdef XENOS_VERTEX_SHADER
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleLevel(g_SamplerDescriptorHeap[samplerDescriptorIndex], centre, 0));
#else
    // Derivees de la coordonnee d'origine : celles du centre sautent d'un texel.
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleGrad(g_SamplerDescriptorHeap[samplerDescriptorIndex], centre, ddx(uv), ddy(uv)));
#endif
}

// Meme filtre avec le niveau donne par l'instruction (pixel shader sans LOD calcule) : pas de derivees.
float4 tfetch2DPoint(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float lod, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float2 uv = xeTexCoord2D(texture, resourceDescriptorIndex, texCoord, offset, denormalized);
    float2 size = getTexture2DDimensions(texture);
    float2 centre = (floor(uv * size + XE_TEXEL_ROUNDING) + 0.5) / size;
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleLevel(g_SamplerDescriptorHeap[samplerDescriptorIndex], centre, lod));
}

#ifndef XENOS_VERTEX_SHADER
float4 tfetch2DBias(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float bias, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float2 uv = xeTexCoord2D(texture, resourceDescriptorIndex, texCoord, offset, denormalized);
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleBias(g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, bias));
}
#endif

float4 tfetch1DDenorm(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    uint2 dimensions = getTexture2DDimensions(texture);
    if (dimensions.y <= 1)
        return xeGammaToLinear(resourceDescriptorIndex, XENOS_SAMPLE(texture, g_SamplerDescriptorHeap[samplerDescriptorIndex], float2((texCoord.x + offset.x + XE_TEXEL_ROUNDING) / float(dimensions.x), 0.5)));
    int width = int(dimensions.x * dimensions.y);
    int texel = clamp(int(floor(texCoord.x + offset.x + XE_TEXEL_ROUNDING)), 0, width - 1);
    return xeGammaToLinear(resourceDescriptorIndex, texture.Load(int3(texel % int(dimensions.x), texel / int(dimensions.x), 0)));
}

float4 tfetch3DDenorm(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    Texture3D<float4> texture = g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    uint width, height, depth, levels;
    texture.GetDimensions(0, width, height, depth, levels);
    return xeGammaToLinear(resourceDescriptorIndex, XENOS_SAMPLE(texture, g_SamplerDescriptorHeap[samplerDescriptorIndex], (texCoord + XE_TEXEL_ROUNDING) / float3(width, height, depth)));
}

float4 tfetch3DDenorm(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float3 offset)
{
    return tfetch3DDenorm(resourceDescriptorIndex, samplerDescriptorIndex, texCoord + offset);
}

// Derivees choisies par le shader (setGradientsH/V, useRegGradients) : `scale` = 2^(niveau du shader + biais de l'instruction) ; le biais de la
// fetch constant est applique par l'echantillonneur hote. Coordonnees en texels : derivees en texels aussi.
float4 tfetch2DGrad(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float3 gradH, float3 gradV, float scale, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float2 uv = xeTexCoord2D(texture, resourceDescriptorIndex, texCoord, offset, denormalized);
    float2 size = denormalized ? xeGuestDimensions(resourceDescriptorIndex, getTexture2DDimensions(texture)) : float2(1.0, 1.0);
    return xeGammaToLinear(resourceDescriptorIndex, texture.SampleGrad(g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, gradH.xy * scale / size, gradV.xy * scale / size));
}

// 1D : une image de hauteur 1 se lit comme une 2D ; repliee en rangees (tfetch1D), elle n'a qu'un niveau.
float4 tfetch1DLevel(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float lod, bool denormalized)
{
    if (getTexture2DDimensions(g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)]).y <= 1)
        return tfetch2DLevel(resourceDescriptorIndex, samplerDescriptorIndex, float2(texCoord.x, 0.0), float2(offset.x, 0.0), lod, denormalized);
    if (denormalized)
        return tfetch1DDenorm(resourceDescriptorIndex, samplerDescriptorIndex, texCoord, offset);
    return tfetch1D(resourceDescriptorIndex, samplerDescriptorIndex, texCoord, offset);
}

float4 tfetch1DGrad(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float3 gradH, float3 gradV, float scale, bool denormalized)
{
    if (getTexture2DDimensions(g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)]).y <= 1)
        return tfetch2DGrad(resourceDescriptorIndex, samplerDescriptorIndex, float2(texCoord.x, 0.0), float2(offset.x, 0.0),
            float3(gradH.x, 0.0, 0.0), float3(gradV.x, 0.0, 0.0), scale, denormalized);
    return tfetch1DLevel(resourceDescriptorIndex, samplerDescriptorIndex, texCoord, offset, 0.0, denormalized);
}

#ifndef XENOS_VERTEX_SHADER
float4 tfetch1DBias(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float bias, bool denormalized)
{
    if (getTexture2DDimensions(g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)]).y <= 1)
        return tfetch2DBias(resourceDescriptorIndex, samplerDescriptorIndex, float2(texCoord.x, 0.0), float2(offset.x, 0.0), bias, denormalized);
    return tfetch1DLevel(resourceDescriptorIndex, samplerDescriptorIndex, texCoord, offset, 0.0, denormalized);
}
#endif

float3 xeTexCoord3D(uint resourceDescriptorIndex, float3 texCoord, float3 offset, bool denormalized)
{
    uint width, height, depth, levels;
    g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].GetDimensions(0, width, height, depth, levels);
    float3 size = float3(width, height, depth);
    return denormalized ? (texCoord + offset + XE_TEXEL_ROUNDING) / size : texCoord + offset / size;
}

float4 tfetch3DLevel(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float3 offset, float lod, bool denormalized)
{
    float3 uv = xeTexCoord3D(resourceDescriptorIndex, texCoord, offset, denormalized);
    return xeGammaToLinear(resourceDescriptorIndex, g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].SampleLevel(g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, lod));
}

float4 tfetch3DGrad(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float3 offset, float3 gradH, float3 gradV, float scale, bool denormalized)
{
    float3 uv = xeTexCoord3D(resourceDescriptorIndex, texCoord, offset, denormalized);
    float3 size = float3(1.0, 1.0, 1.0);
    if (denormalized)
    {
        uint width, height, depth, levels;
        g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].GetDimensions(0, width, height, depth, levels);
        size = float3(width, height, depth);
    }
    return xeGammaToLinear(resourceDescriptorIndex, g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].SampleGrad(
        g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, gradH * scale / size, gradV * scale / size));
}

#ifndef XENOS_VERTEX_SHADER
float4 tfetch3DBias(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float3 offset, float bias, bool denormalized)
{
    float3 uv = xeTexCoord3D(resourceDescriptorIndex, texCoord, offset, denormalized);
    return xeGammaToLinear(resourceDescriptorIndex, g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].SampleBias(g_SamplerDescriptorHeap[samplerDescriptorIndex], uv, bias));
}
#endif

#endif

#ifdef XENOS_NGPU_EXT
#ifdef __spirv__

// Memory export, as the SDK's translator does it: eA holds the stream (base address, index, format, count) in the
// bits of a float4, eM0 to eM4 the elements, written in the format and byte order the stream names.
uint exportSwap(uint v, uint endian)
{
    if (endian == 1)
        return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
    if (endian == 2 || endian >= 4)
        return (v << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
    if (endian == 3)
        return (v << 16) | (v >> 16);
    return v;
}

uint4 exportSwap128(uint4 v, uint endian)
{
    if (endian == 4)
        v = v.yxwz;
    else if (endian == 5)
        v = v.wzyx;
    return uint4(exportSwap(v.x, endian), exportSwap(v.y, endian), exportSwap(v.z, endian), exportSwap(v.w, endian));
}

// The element as dwords; log2Size is its size in bytes (7 when the format is not one memory export takes).
uint4 exportPack(float4 v, uint format, bool swapRedBlue, bool isSigned, bool isNorm, out uint log2Size)
{
    if (swapRedBlue)
        v = v.zyxw;
    uint4 widths = 0;
    log2Size = 2;
    switch (format)
    {
    case 2: case 8: case 9: widths = uint4(8, 0, 0, 0); log2Size = 0; break;
    case 3: widths = uint4(5, 5, 5, 1); log2Size = 1; break;
    case 4: widths = uint4(5, 6, 5, 0); log2Size = 1; break;
    case 5: widths = uint4(5, 5, 6, 0); log2Size = 1; break;
    case 6: case 14: case 50: widths = uint4(8, 8, 8, 8); break;
    case 7: case 54: widths = uint4(10, 10, 10, 2); break;
    case 10: widths = uint4(8, 8, 0, 0); log2Size = 1; break;
    case 15: widths = uint4(4, 4, 4, 4); log2Size = 1; break;
    case 16: case 55: widths = uint4(11, 11, 10, 0); break;
    case 17: case 56: widths = uint4(10, 11, 11, 0); break;
    case 24: widths = uint4(16, 0, 0, 0); log2Size = 1; break;
    case 25: widths = uint4(16, 16, 0, 0); break;
    case 26: widths = uint4(16, 16, 16, 16); log2Size = 3; break;
    case 30: log2Size = 1; return uint4(f32tof16(v.x), 0, 0, 0);
    case 31: log2Size = 2; return uint4(f32tof16(v.x) | (f32tof16(v.y) << 16), 0, 0, 0);
    case 32: log2Size = 3; return uint4(f32tof16(v.x) | (f32tof16(v.y) << 16), f32tof16(v.z) | (f32tof16(v.w) << 16), 0, 0);
    case 36: log2Size = 2; return uint4(asuint(v.x), 0, 0, 0);
    case 37: log2Size = 3; return uint4(asuint(v.x), asuint(v.y), 0, 0);
    case 38: log2Size = 4; return asuint(v);
    default: log2Size = 7; return 0;
    }
    uint4 packed = 0;
    uint offset = 0;
    for (uint c = 0; c < 4; ++c)
    {
        uint width = widths[c];
        if (width == 0)
            break;
        float f = isnan(v[c]) ? 0.0 : v[c];
        uint bits;
        if (isSigned)
        {
            if (isNorm)
                f = clamp(f, -1.0, 1.0) * float((1u << (width - 1)) - 1);
            bits = uint(int(f + (f < 0.0 ? -0.5 : 0.5)));
        }
        else
        {
            if (isNorm)
                f = saturate(f) * float((1u << width) - 1);
            bits = uint(max(f, 0.0) + 0.5);
        }
        bits &= (1u << width) - 1;
        // Two 16-bit components share each dword.
        uint dword = log2Size == 3 ? c / 2 : 0;
        uint shift = log2Size == 3 ? (c & 1) * 16 : offset;
        packed[dword] |= bits << shift;
        offset += width;
    }
    return packed;
}

// Where a guest address (and the bytes after it) are in the export buffer, 0 outside every region. `page`: the word that tells the
// host that this 4 KiB page was written (region.w: offset of the region's page words; 0 = the host does not ask).
uint64_t exportAddress(uint address, uint size, out uint64_t page)
{
    page = 0;
    [unroll]
    for (uint i = 0; i < EXPORT_REGION_COUNT; ++i)
    {
        uint4 region = vk::RawBufferLoad<uint4>(g_ExportRegions + i * 16);
        if (address >= region.x && address + size <= region.y)
        {
            if (region.w != 0)
                page = g_ExportMemory + region.w + (((address - region.x) >> 12) << 2);
            return g_ExportMemory + region.z + (address - region.x);
        }
    }
    return 0;
}

void memExport(float4 eA, float4 eM0, float4 eM1, float4 eM2, float4 eM3, float4 eM4, uint written)
{
    uint4 stream = asuint(eA);
    // The hardware validates the upper bits of the stream.
    if (any((stream >> uint4(30, 23, 23, 23)) != uint4(1, 0x96, 0x96, 0x96)))
        return;
    uint info = stream.z;
    uint endian = info & 7;
    uint format = (info >> 8) & 63;
    bool isSigned = (info & (1u << 16)) != 0;
    bool isNorm = (info & (1u << 17)) == 0;
    bool swapRedBlue = (info & (1u << 19)) != 0;
    uint index = stream.y & 0x7FFFFF;
    uint count = stream.w & 0x7FFFFF;
    // Elements past the end of the stream are not stored.
    uint remaining = uint(clamp(int(count) - int(index), 0, 5));
    float4 elements[5] = { eM0, eM1, eM2, eM3, eM4 };
    [unroll]
    for (uint i = 0; i < 5; ++i)
    {
        if ((written & (1u << i)) == 0 || i >= remaining)
            continue;
        uint log2Size;
        uint4 value = exportSwap128(exportPack(elements[i], format, swapRedBlue, isSigned, isNorm, log2Size), endian);
        if (log2Size > 4)
            continue;
        uint address = (stream.x << 2) + ((index + i) << log2Size);
        uint64_t page;
        uint64_t target = exportAddress(address, 1u << log2Size, page);
        if (target == 0)
            continue;
        if (page != 0)
            vk::RawBufferStore<uint>(page, 1u);   // same value from every invocation: no race
#ifdef __HLSL_ENABLE_16_BIT
        // 16-bit element: stored alone. A read-modify-write of its dword races with the neighbouring element written by another
        // invocation (Kinect view of the Dashboard menu: k_16 per vertex, every other texel lost).
        if (log2Size == 1)
        {
            vk::RawBufferStore<uint16_t>(target, uint16_t(value.x & 0xFFFFu), 2);
        }
        else
#endif
        if (log2Size < 2)
        {
            // Part of a dword: the rest is kept.
            uint shift = (address & (log2Size == 0 ? 3 : 2)) * 8;
            uint64_t dword = target - (address & 3);
            uint mask = (log2Size == 0 ? 0xFFu : 0xFFFFu) << shift;
            vk::RawBufferStore<uint>(dword, (vk::RawBufferLoad<uint>(dword) & ~mask) | ((value.x << shift) & mask));
        }
        else
        {
            for (uint d = 0; d < (1u << (log2Size - 2)); ++d)
                vk::RawBufferStore<uint>(target + d * 4, value[d]);
        }
    }
}

#endif
#endif

// getCompTexLOD : niveau de detail non borne (derivees du quad), recopie dans les 4 composantes (le shader lit .x).
float4 getLod2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float lod = texture.CalculateLevelOfDetailUnclamped(g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord);
    return float4(lod, lod, lod, lod);
}

float4 getLod3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    float lod = g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].CalculateLevelOfDetailUnclamped(g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord);
    return float4(lod, lod, lod, lod);
}

// getWeights : poids du filtrage lineaire (x, y, z) ; `denormalized` : coordonnees deja en texels.
float4 getWeights2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, bool denormalized)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    float2 texel = denormalized ? texCoord : texCoord * getTexture2DDimensions(texture);
    return float4(select(isnan(texCoord), 0.0, frac(texel + offset - 0.5)), 0.0, 0.0);
}

float4 getWeights3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, bool denormalized)
{
    uint width, height, depth, levels;
    g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].GetDimensions(0, width, height, depth, levels);
    float3 texel = denormalized ? texCoord : texCoord * float3(width, height, depth);
    return float4(select(isnan(texCoord), 0.0, frac(texel - 0.5)), 0.0);
}

// getBCF : part de la couleur de bord dans un filtrage lineaire, soit le poids des texels hors de la texture. `?` suppose l'adressage par bord
// (le mode de la fetch constant n'est pas connu du shader) ; non mesure sur console.
float xeBorderWeight(float texel, float size)
{
    float position = texel - 0.5;
    float first = floor(position);
    float weight = position - first;
    return (first < 0.0 || first >= size ? 1.0 - weight : 0.0) + (first + 1.0 < 0.0 || first + 1.0 >= size ? weight : 0.0);
}

float4 getBCF1D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, bool denormalized)
{
    uint2 size = getTexture2DDimensions(g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)]);
    float width = float(size.x * size.y);
    float fraction = xeBorderWeight((denormalized ? texCoord.x : texCoord.x * width) + offset.x, width);
    return float4(fraction, fraction, fraction, fraction);
}

float4 getBCF2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, bool denormalized)
{
    float2 size = getTexture2DDimensions(g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)]);
    float2 texel = (denormalized ? texCoord : texCoord * size) + offset;
    float fraction = 1.0 - (1.0 - xeBorderWeight(texel.x, size.x)) * (1.0 - xeBorderWeight(texel.y, size.y));
    return float4(fraction, fraction, fraction, fraction);
}

float4 getBCF3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, bool denormalized)
{
    uint width, height, depth, levels;
    g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].GetDimensions(0, width, height, depth, levels);
    float3 size = float3(width, height, depth);
    float3 texel = denormalized ? texCoord : texCoord * size;
    float fraction = 1.0 - (1.0 - xeBorderWeight(texel.x, size.x)) * (1.0 - xeBorderWeight(texel.y, size.y)) * (1.0 - xeBorderWeight(texel.z, size.z));
    return float4(fraction, fraction, fraction, fraction);
}

float w0(float a)
{
    return (1.0f / 6.0f) * (a * (a * (-a + 3.0f) - 3.0f) + 1.0f);
}

float w1(float a)
{
    return (1.0f / 6.0f) * (a * a * (3.0f * a - 6.0f) + 4.0f);
}

float w2(float a)
{
    return (1.0f / 6.0f) * (a * (a * (-3.0f * a + 3.0f) + 3.0f) + 1.0f);
}

float w3(float a)
{
    return (1.0f / 6.0f) * (a * a * a);
}

float g0(float a)
{
    return w0(a) + w1(a);
}

float g1(float a)
{
    return w2(a) + w3(a);
}

float h0(float a)
{
    return -1.0f + w1(a) / (w0(a) + w1(a)) + 0.5f;
}

float h1(float a)
{
    return 1.0f + w3(a) / (w2(a) + w3(a)) + 0.5f;
}

float4 tfetch2DBicubic(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)];
    SamplerState samplerState = g_SamplerDescriptorHeap[samplerDescriptorIndex];
    uint2 dimensions = getTexture2DDimensions(texture);
    
    float x = texCoord.x * dimensions.x + offset.x;
    float y = texCoord.y * dimensions.y + offset.y;

    x -= 0.5f;
    y -= 0.5f;
    float px = floor(x);
    float py = floor(y);
    float fx = x - px;
    float fy = y - py;

    float g0x = g0(fx);
    float g1x = g1(fx);
    float h0x = h0(fx);
    float h1x = h1(fx);
    float h0y = h0(fy);
    float h1y = h1(fy);

    float4 r =
        g0(fy) * (g0x * XENOS_SAMPLE(texture, samplerState, float2(px + h0x, py + h0y) / float2(dimensions)) +
            g1x * XENOS_SAMPLE(texture, samplerState, float2(px + h1x, py + h0y) / float2(dimensions))) +
        g1(fy) * (g0x * XENOS_SAMPLE(texture, samplerState, float2(px + h0x, py + h1y) / float2(dimensions)) +
            g1x * XENOS_SAMPLE(texture, samplerState, float2(px + h1x, py + h1y) / float2(dimensions)));

    return xeGammaToLinear(resourceDescriptorIndex, r);
}

float4 tfetch3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    return xeGammaToLinear(resourceDescriptorIndex, XENOS_SAMPLE(g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)], g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord));
}

float4 tfetch3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float3 offset)
{
    uint width, height, depth, levels;
    g_Texture3DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].GetDimensions(0, width, height, depth, levels);
    return tfetch3D(resourceDescriptorIndex, samplerDescriptorIndex, texCoord + offset / float3(width, height, depth));
}

// Cube comme la console : l'instruction cube donne (tc, sc, 2 * axe majeur, face), le shader en tire (s, t) = (sc, tc) / |2 ma| + 1.5 dans
// [1, 2], et le fetch (s, t, face) reconstruit la direction.
float4 cube(float3 direction)
{
    float3 a = abs(direction);
    if (a.z >= a.x && a.z >= a.y)
        return float4(-direction.y, direction.z < 0.0 ? -direction.x : direction.x, 2.0 * direction.z, direction.z < 0.0 ? 5.0 : 4.0);
    if (a.y >= a.x)
        return float4(direction.y < 0.0 ? -direction.z : direction.z, direction.x, 2.0 * direction.y, direction.y < 0.0 ? 3.0 : 2.0);
    return float4(-direction.y, direction.x < 0.0 ? direction.z : -direction.z, 2.0 * direction.x, direction.x < 0.0 ? 1.0 : 0.0);
}

float3 xeCubeDirection(float3 coordinate)
{
    float sc = coordinate.x * 2.0 - 3.0;
    float tc = coordinate.y * 2.0 - 3.0;
    uint face = uint(clamp(coordinate.z, 0.0, 5.0));
    float sign = (face & 1) != 0 ? -1.0 : 1.0;
    if (face >= 4)
        return float3(sc * sign, -tc, sign);
    if (face >= 2)
        return float3(sc, sign, tc * sign);
    return float3(sign, -tc, -sc * sign);
}

float4 tfetchCube(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    return xeGammaToLinear(resourceDescriptorIndex, XENOS_SAMPLE(g_TextureCubeDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)], g_SamplerDescriptorHeap[samplerDescriptorIndex], xeCubeDirection(texCoord)));
}

float4 tfetchCubeLevel(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float lod)
{
    return xeGammaToLinear(resourceDescriptorIndex, g_TextureCubeDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].SampleLevel(g_SamplerDescriptorHeap[samplerDescriptorIndex], xeCubeDirection(texCoord), lod));
}

// Derivees du shader : deja dans l'espace du cube.
float4 tfetchCubeGrad(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float3 gradH, float3 gradV, float scale)
{
    return xeGammaToLinear(resourceDescriptorIndex, g_TextureCubeDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].SampleGrad(
        g_SamplerDescriptorHeap[samplerDescriptorIndex], xeCubeDirection(texCoord), gradH * scale, gradV * scale));
}

#ifndef XENOS_VERTEX_SHADER
float4 tfetchCubeBias(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, float bias)
{
    return xeGammaToLinear(resourceDescriptorIndex, g_TextureCubeDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].SampleBias(g_SamplerDescriptorHeap[samplerDescriptorIndex], xeCubeDirection(texCoord), bias));
}
#endif

float4 getLodCube(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord)
{
    float lod = g_TextureCubeDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].CalculateLevelOfDetailUnclamped(g_SamplerDescriptorHeap[samplerDescriptorIndex], xeCubeDirection(texCoord));
    return float4(lod, lod, lod, lod);
}

float4 getWeightsCube(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, bool denormalized)
{
    uint width, height, levels;
    g_TextureCubeDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)].GetDimensions(0, width, height, levels);
    return float4(select(isnan(texCoord.xy), 0.0, frac(texCoord.xy * float2(width, height) - 0.5)), 0.0, 0.0);
}

float4 tfetchR11G11B10(uint4 value)
{
    if (g_SpecConstants() & SPEC_CONSTANT_R11G11B10_NORMAL)
    {
        return float4(
            (value.x & 0x00000400 ? -1.0 : 0.0) + ((value.x & 0x3FF) / 1024.0),
            (value.x & 0x00200000 ? -1.0 : 0.0) + (((value.x >> 11) & 0x3FF) / 1024.0),
            (value.x & 0x80000000 ? -1.0 : 0.0) + (((value.x >> 22) & 0x1FF) / 512.0),
            0.0);
    }
    else if (g_SpecConstants() & SPEC_CONSTANT_HALF_NORMAL)
    {
        return f16tof32(value);
    }
    else if (g_SpecConstants() & SPEC_CONSTANT_BYTE_NORMAL)
    {
        return float4(value);
    }
    else
    {
        return asfloat(value);
    }
}

// Composantes d'un element de sommet Xenos (mots en petit-boutiste). flags : 1 signe, 2 entier (sinon normalise).
float xeRawComponent(uint bits, uint width, uint flags)
{
    bool isSigned = (flags & 1) != 0, isInteger = (flags & 2) != 0;
    if (isSigned)
    {
        int v = int(bits << (32 - width)) >> (32 - width);
        return isInteger ? float(v) : max(float(v) / float((1u << (width - 1)) - 1), -1.0);
    }
    return isInteger ? float(bits) : float(bits) / float(width == 32 ? 4294967295.0 : float((1u << width) - 1));
}

uint xeVertexBytes(uint format)
{
    return (format == 38 || format == 35) ? 16 : format == 57 ? 12 : (format == 37 || format == 34 || format == 26 || format == 32) ? 8 : 4;
}

float4 xeVertexDecode(uint4 w, uint format, uint flags, int expAdjust)
{
    float4 v = float4(0.0, 0.0, 0.0, 1.0);
    switch (format)
    {
    case 6: v = float4(xeRawComponent(w.x & 0xFF, 8, flags), xeRawComponent((w.x >> 8) & 0xFF, 8, flags),
                       xeRawComponent((w.x >> 16) & 0xFF, 8, flags), xeRawComponent(w.x >> 24, 8, flags)); break;
    case 7: v = float4(xeRawComponent(w.x & 0x3FF, 10, flags), xeRawComponent((w.x >> 10) & 0x3FF, 10, flags),
                       xeRawComponent((w.x >> 20) & 0x3FF, 10, flags), xeRawComponent(w.x >> 30, 2, flags)); break;
    case 16: v = float4(xeRawComponent(w.x & 0x7FF, 11, flags), xeRawComponent((w.x >> 11) & 0x7FF, 11, flags),
                        xeRawComponent(w.x >> 22, 10, flags), 1.0); break;
    case 17: v = float4(xeRawComponent(w.x & 0x3FF, 10, flags), xeRawComponent((w.x >> 10) & 0x7FF, 11, flags),
                        xeRawComponent(w.x >> 21, 11, flags), 1.0); break;
    case 25: v = float4(xeRawComponent(w.x & 0xFFFF, 16, flags), xeRawComponent(w.x >> 16, 16, flags), 0.0, 1.0); break;
    case 26: v = float4(xeRawComponent(w.x & 0xFFFF, 16, flags), xeRawComponent(w.x >> 16, 16, flags),
                        xeRawComponent(w.y & 0xFFFF, 16, flags), xeRawComponent(w.y >> 16, 16, flags)); break;
    case 31: v = float4(f16tof32(w.x), f16tof32(w.x >> 16), 0.0, 1.0); break;
    case 32: v = float4(f16tof32(w.x), f16tof32(w.x >> 16), f16tof32(w.y), f16tof32(w.y >> 16)); break;
    case 33: v = float4(xeRawComponent(w.x, 32, flags), 0.0, 0.0, 1.0); break;
    case 34: v = float4(xeRawComponent(w.x, 32, flags), xeRawComponent(w.y, 32, flags), 0.0, 1.0); break;
    case 35: v = float4(xeRawComponent(w.x, 32, flags), xeRawComponent(w.y, 32, flags), xeRawComponent(w.z, 32, flags), xeRawComponent(w.w, 32, flags)); break;
    case 36: v = float4(asfloat(w.x), 0.0, 0.0, 1.0); break;
    case 37: v = float4(asfloat(w.xy), 0.0, 1.0); break;
    case 57: v = float4(asfloat(w.xyz), 1.0); break;
    case 38: v = asfloat(w); break;
    }
    return v * exp2(float(expAdjust));
}

// vfetch à indice calculé (palette d'os, instances) : table de 32 entrées de 32 octets à SharedConstants + 288, remplie
// par l'hôte. Entrée : adresse (uint2), pas en dwords | format << 8, décalage en dwords (signé), taille en octets, puis
// signé | entier << 1 | exposant << 2 (6 bits signés) | choix << 8 (3 bits par composante : 0-3 source, 4 zéro, 5 un ; le
// swizzle du vfetch patché par D3D, rapporté à celui du conteneur). Données déjà converties en petit-boutiste par l'hôte.
#ifdef __spirv__
float xeVertexSelect(float4 v, uint source)
{
    source &= 7;
    return source == 0 ? v.x : source == 1 ? v.y : source == 2 ? v.z : source == 3 ? v.w : source == 5 ? 1.0 : 0.0;
}

// [noinline] : recopie a chaque vfetch, le decodeur de formats multipliait par 10 la taille du SPIR-V et le temps de DXC.
[noinline]
float4 xeIndexedVertexFetch(uint element, float index, bool rounded)
{
    uint64_t entry = g_PushConstants.SharedConstants + XE_SC_INDEXED_FETCHES + element * XE_INDEXED_FETCH_SIZE;
    uint4 e = vk::RawBufferLoad<uint4>(entry);
    uint2 f = vk::RawBufferLoad<uint2>(entry + 16);
    uint64_t base = (uint64_t(e.y) << 32) | uint64_t(e.x);
    if (base == 0)
        return 0.0;
    uint format = (e.z >> 8) & 0x3F;
    int i = int(rounded ? floor(index + 0.5) : floor(index));
    int dword = max(i, 0) * int(e.z & 0xFF) + asint(e.w);
    uint bytes = xeVertexBytes(format);
    if (dword < 0 || uint(dword) * 4 + bytes > f.x)
        return 0.0;
    uint64_t at = base + uint64_t(dword) * 4;
    uint4 w = uint4(vk::RawBufferLoad<uint>(at), bytes > 4 ? vk::RawBufferLoad<uint>(at + 4) : 0u,
                    bytes > 8 ? vk::RawBufferLoad<uint>(at + 8) : 0u, bytes > 12 ? vk::RawBufferLoad<uint>(at + 12) : 0u);
    // Export memoire consomme sur le GPU : la donnee est lue dans la fenetre d'export, encore dans l'ordre des octets de l'invite.
    uint endian = vk::RawBufferLoad<uint>(entry + 24);
    if (endian == 1u || endian == 2u)
        w = ((w & 0x00FF00FFu) << 8) | ((w >> 8) & 0x00FF00FFu);
    if (endian == 2u || endian == 3u)
        w = (w << 16) | (w >> 16);
    float4 v = xeVertexDecode(w, format, f.y, int(f.y << 24) >> 26);
    uint s = f.y >> 8;
    return float4(xeVertexSelect(v, s), xeVertexSelect(v, s >> 3), xeVertexSelect(v, s >> 6), xeVertexSelect(v, s >> 9));
}
#else
float4 xeIndexedVertexFetch(uint element, float index, bool rounded)
{
    return 0.0;
}
#endif

#if defined(XENOS_NGPU_EXT) && defined(__spirv__)
// vfetch hors en-tete (rendu natif ngpu) : table par emplacement de fetch constante (0..95) a SharedConstants + 1552,
// {adresse basse, haute, taille, 0}, donnees en petit-boutiste (converties par l'hote).
// Indice du sommet invite (+ 3088 : {base, listes de rectangles}) : le rendu developpe un rectangle en 4 sommets hote ; le 4e
// (v1 + v2 - v0, apres le VS sur le materiel) est code -(1 + indice de v0) et recompose par xeRawVertexFetch.
float xeVertexIndex(uint vertexId)
{
    int2 v = vk::RawBufferLoad<int2>(g_PushConstants.SharedConstants + XE_SC_VERTEX_BASE);
    if (v.y == 0)
        return float(int(vertexId) + v.x);
    int first = v.x + int(vertexId / 4) * 3;
    uint k = vertexId % 4;
    return k < 3 ? float(first + int(k)) : -float(first + 1);
}

float4 xeRawVertexFetchAt(uint4 e, int i, uint stride, int offset, uint format, uint flags, int expAdjust);

float4 xeRawVertexFetch(uint slot, float index, bool rounded, uint stride, int offset, uint format, uint flags, int expAdjust)
{
    uint4 e = vk::RawBufferLoad<uint4>(g_PushConstants.SharedConstants + XE_SC_RAW_FETCHES + slot * XE_RAW_FETCH_SIZE);
    if (e.x == 0 && e.y == 0)
        return 0.0;  // table vide (hors frontal PM4) : comme un vfetch hors en-tete avant (zero)
    if (index < 0.0)
    {
        int first = int(-index) - 1;
        float4 a = xeRawVertexFetchAt(e, first, stride, offset, format, flags, expAdjust);
        float4 b = xeRawVertexFetchAt(e, first + 1, stride, offset, format, flags, expAdjust);
        float4 c = xeRawVertexFetchAt(e, first + 2, stride, offset, format, flags, expAdjust);
        return b + c - a;
    }
    return xeRawVertexFetchAt(e, int(rounded ? floor(index + 0.5) : floor(index)), stride, offset, format, flags, expAdjust);
}

float4 xeRawVertexFetchAt(uint4 e, int i, uint stride, int offset, uint format, uint flags, int expAdjust)
{
    uint64_t base = (uint64_t(e.y) << 32) | uint64_t(e.x);
    int dword = max(i, 0) * int(stride) + offset;
    uint bytes = xeVertexBytes(format);
    if (dword < 0 || uint(dword) * 4 + bytes > e.z)
        return float4(0.0, 0.0, 0.0, 1.0);
    uint64_t at = base + uint64_t(dword) * 4;
    uint4 w = uint4(vk::RawBufferLoad<uint>(at), bytes > 4 ? vk::RawBufferLoad<uint>(at + 4) : 0u,
                    bytes > 8 ? vk::RawBufferLoad<uint>(at + 8) : 0u, bytes > 12 ? vk::RawBufferLoad<uint>(at + 12) : 0u);
    return xeVertexDecode(w, format, flags, expAdjust);
}
#endif

float4 tfetchTexcoord(uint swappedTexcoords, float4 value, uint semanticIndex)
{
    return (swappedTexcoords & (1ull << semanticIndex)) != 0 ? value.yxwz : value;
}

float4 dst(float4 src0, float4 src1)
{
    float4 dest;
    dest.x = 1.0;
    dest.y = src0.y * src1.y;
    dest.z = src0.z;
    dest.w = src1.w;
    return dest;
}

float4 max4(float4 src0)
{
    return max(max(src0.x, src0.y), max(src0.z, src0.w));
}

float2 getPixelCoord(uint resourceDescriptorIndex, float2 texCoord)
{
    return getTexture2DDimensions(g_Texture2DDescriptorHeap[XE_HEAP_INDEX(resourceDescriptorIndex)]) * texCoord;
}

float computeMipLevel(float2 pixelCoord)
{
    float2 dx = ddx(pixelCoord);
    float2 dy = ddy(pixelCoord);
    float deltaMaxSqr = max(dot(dx, dx), dot(dy, dy));
    return max(0.0, 0.5 * log2(deltaMaxSqr));
}

#endif

#endif
