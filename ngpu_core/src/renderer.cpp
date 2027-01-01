// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - noyau de rendu natif Vulkan commun (XenonDash, P8).
// Reprise de Skate1Native (Kurtisone/Skate1Recompiled, GPL-3.0), src/native_gpu/renderer.cpp, commit 81805f51 ;
// ce moteur reprend lui-meme les structures du renderer d'Unleashed Recompiled (hedge-dev, GPL-3.0, tas bindless,
// constantes partagees XenosRecomp). Texte d'origine : "skate1 - native D3D layer: renderer".
// Modifications par rapport a Skate1Native (voir docs/ngpu_core.md) : cache de shaders via ShaderProvider au lieu
// des tables compilees, listes de shaders d'interface et plage de pitch de la scene dans un Profile, taille du
// tampon d'indices/sommets en ligne (UP) ; aucune dependance au jeu ni au runtime.

#include <bit>
#include <optional>
#include "renderer.h"
#include "device_layout.h"
#include "occlusion.h"

#include "stat_clock.h"

#include <string_view>
#include <set>
#include <numeric>
#include <tuple>
#include <cfloat>
#include <thread>
#include <type_traits>
#include "parallel.h"
#include "vertex_index.h"
#include "../translator/XenosRecomp/shader_common.h"  // contrat traducteur <-> rendu
#include "vertex_convert.h"
#include "index_rewrite.h"
#include "resolve_target.h"
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unistd.h>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <plume_vulkan.h>
#include "host_memory.h"

#include "shaders/native_shaders.h"
#include "shaders/alias_depth_cs.h"
#include "shaders/export_swap_cs.h"

using namespace plume;

namespace native_gpu {

namespace {

// Bindless heap sizes.
constexpr uint32_t kTextureHeapSize = 8192;
constexpr uint32_t kSamplerHeapSize = 256;
// Largest EDRAM surface height: 10 MB of EDRAM.
constexpr uint32_t kMaxSurfaceHeight = 2048;

// Texture resolue a l'echelle de rendu (indice de descripteur du shader).
constexpr uint32_t kRenderScaledTexture = XE_RENDER_SCALED;

// XenosRecomp's shared constants (SharedConstants in Unleashed's video.cpp).
struct SharedConstants {
  uint32_t texture2DIndices[16]{};
  uint32_t texture3DIndices[16]{};
  uint32_t textureCubeIndices[16]{};
  uint32_t samplerIndices[16]{};
  uint32_t booleans{};
  uint32_t swappedTexcoords{};
  float halfPixelOffsetX{};
  float halfPixelOffsetY{};
  float alphaThreshold{};
  // Pixel hote -> pixel invite (XenosRecomp g_PixelScale) : 1 / echelle de rendu de la cible, pour la position du pixel lue par un PS.
  float pixelScaleX = 1.0f;
  float pixelScaleY = 1.0f;
  uint32_t padding{};
  // XenosRecomp's xeIndexedVertexFetch table (SharedConstants + 288), by vertex element rank.
  struct IndexedFetch {
    uint32_t address_low, address_high, stride_format;
    int32_t offset;
    uint32_t size, flags, padding[2];
  } indexedFetches[32]{};
  // Pixel shader loop constants i16..i31 (XenosRecomp patch 0010): the iteration count is the low byte.
  uint32_t pixelLoops[16]{};
  // Export memoire (XenosRecomp XENOS_NGPU_EXT) : adresse du tampon d'export, puis fenetres {debut, fin, decalage} invitees.
  uint64_t exportMemory{};
  uint64_t padding2{};
  struct ExportRegion {
    uint32_t start, end, offset, written;   // written : decalage des mots « page ecrite » de la fenetre
  } exportRegions[8]{};
  // Transformation de position des VS (XenosRecomp g_ScreenMul / g_ScreenAdd) : identite, sauf sommets en coordonnees de fenetre.
  float screenMul[4] = {1.0f, 1.0f, 1.0f, 0.0f};
  float screenAdd[4] = {};
  // vfetch hors en-tete (XenosRecomp xeRawVertexFetch, XENOS_NGPU_EXT) : fetch constantes de sommets par emplacement, donnees
  // en petit-boutiste dans le tampon d'envoi. Remplie pour les dessins du frontal PM4 seulement.
  struct RawFetch {
    uint32_t address_low, address_high, size, padding;
  } rawFetches[96]{};
  // xeVertexIndex : indice invite = base + SV_VertexID, ou rectangles developpes en 4 sommets (rects != 0).
  int32_t vertexBase = 0;
  uint32_t vertexRects = 0;
  uint32_t padding3[2]{};
  // Echantillonneurs de VS (XenosRecomp, registres 0-3) : fetch constantes 16-19.
  uint32_t vsTexture2DIndices[4]{};
  uint32_t vsTexture3DIndices[4]{};
  uint32_t vsTextureCubeIndices[4]{};
  uint32_t vsSamplerIndices[4]{};
  // Constantes de boucle des vertex shaders i0..i15 (XenosRecomp) : nombre de tours dans l'octet bas, comme pixelLoops.
  uint32_t vertexLoops[16]{};
  // Plans de coupe utilisateur (XenosRecomp xeClipDistances), lus pour les seuls plans de SPEC_CONSTANT_CLIP_PLANES_SHIFT.
  float clipPlanes[6][4]{};
  // Texels hote par texel invite des textures kRenderScaledTexture (XenosRecomp g_TexelScale).
  float texelScaleX = 1.0f;
  float texelScaleY = 1.0f;
  uint32_t padding4[2]{};
  // Les 256 booleens (XenosRecomp xeBooleanWord) : 4 mots de vertex shader puis 4 de pixel shader ; `booleans` en garde 16 par etape.
  uint32_t booleanWords[8]{};
  // 2^color_exp_bias par cible (XenosRecomp g_ColorScale).
  float colorScale[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  // XenosRecomp g_PointParameters : diametre constant, pixels hote par pixel invite, diametres minimal et maximal.
  float pointParameters[4] = {1.0f, 1.0f, 0.0f, 1024.0f};
  uint32_t primitiveClass = 0;   // 0 triangles, 1 points, 2 lignes (param_gen)
  uint32_t vertexKillAnd = 0;    // PA_CL_CLIP_CNTL.vtx_kill_or nul
  uint32_t alphaToMaskOffsets = 0;  // RB_COLORCONTROL bits 24-31
  uint32_t padding5 = 0;
};
// Chaque champ a la place que le HLSL lit (shader_common.h).
#define XE_AT(field, name) static_assert(offsetof(SharedConstants, field) == XE_SC_##name, #name)
XE_AT(texture2DIndices, TEXTURE2D_INDICES);
XE_AT(texture3DIndices, TEXTURE3D_INDICES);
XE_AT(textureCubeIndices, TEXTURECUBE_INDICES);
XE_AT(samplerIndices, SAMPLER_INDICES);
XE_AT(booleans, BOOLEANS);
XE_AT(swappedTexcoords, SWAPPED_TEXCOORDS);
XE_AT(halfPixelOffsetX, HALF_PIXEL_OFFSET);
XE_AT(alphaThreshold, ALPHA_THRESHOLD);
XE_AT(pixelScaleX, PIXEL_SCALE);
XE_AT(indexedFetches, INDEXED_FETCHES);
XE_AT(pixelLoops, PIXEL_LOOPS);
XE_AT(exportMemory, EXPORT_MEMORY);
XE_AT(exportRegions, EXPORT_REGIONS);
XE_AT(screenMul, SCREEN_MUL);
XE_AT(screenAdd, SCREEN_ADD);
XE_AT(rawFetches, RAW_FETCHES);
XE_AT(vertexBase, VERTEX_BASE);
XE_AT(vsTexture2DIndices, VS_TEXTURE_INDICES);
XE_AT(vsSamplerIndices, VS_SAMPLER_INDICES);
XE_AT(vertexLoops, VERTEX_LOOPS);
XE_AT(clipPlanes, CLIP_PLANES);
XE_AT(texelScaleX, TEXEL_SCALE);
XE_AT(booleanWords, BOOLEAN_WORDS);
XE_AT(colorScale, COLOR_SCALE);
XE_AT(pointParameters, POINT_PARAMETERS);
XE_AT(primitiveClass, PRIMITIVE_CLASS);
XE_AT(vertexKillAnd, VERTEX_KILL_AND);
XE_AT(alphaToMaskOffsets, ALPHA_TO_MASK_OFFSETS);
#undef XE_AT
static_assert(offsetof(SharedConstants, vertexRects) == XE_SC_VERTEX_BASE + 4);
static_assert(sizeof(SharedConstants::IndexedFetch) == XE_INDEXED_FETCH_SIZE && std::size(SharedConstants{}.indexedFetches) == XE_INDEXED_FETCH_COUNT);
static_assert(sizeof(SharedConstants::RawFetch) == XE_RAW_FETCH_SIZE && std::size(SharedConstants{}.rawFetches) == XE_RAW_FETCH_COUNT);
static_assert(std::size(SharedConstants{}.exportRegions) == XE_EXPORT_REGION_COUNT);
static_assert(kTextureHeapSize <= XE_HEAP_SLOT_MASK + 1);
static_assert(XE_COMPONENT_BITS == (0xFu << XE_GAMMA_COMPONENTS_SHIFT | 0xFu << XE_ENCODED_COMPONENTS_SHIFT | 0xFu << XE_BIASED_COMPONENTS_SHIFT |
                                    0xFu << XE_SIGNED_COMPONENTS_SHIFT));

struct ResolvePushConstants {
  uint32_t source_index;
  uint32_t mode;  // 0 color * scale, 1 depth packed as D24S8 in 8_8_8_8
  float scale;
  int32_t offset_x;
  int32_t offset_y;
  uint32_t stencil_index;
};

RenderStencilFaceDesc StencilFace(uint32_t func, uint32_t fail, uint32_t zpass, uint32_t zfail) {
  RenderStencilFaceDesc face;
  face.compareFunction = RenderComparisonFunction(func + 1);
  face.failOp = RenderStencilOp(fail + 1);
  face.passOp = RenderStencilOp(zpass + 1);
  face.depthFailOp = RenderStencilOp(zfail + 1);
  return face;
}

// Vertex input location of (usage, index): shader_common.h, XE_VERTEX_USAGE_LOCATIONS.
int32_t UsageLocation(uint32_t usage, uint32_t index) {
  static constexpr struct {
    uint32_t usage, index, location;
  } kLocations[] = {
#define XE_LOCATION(usage, index, location) {usage, index, location},
      XE_VERTEX_USAGE_LOCATIONS(XE_LOCATION)
#undef XE_LOCATION
  };
  for (const auto& entry : kLocations) {
    if (entry.usage == usage && entry.index == index) return int32_t(entry.location);
  }
  return -1;
}

// XenosRecomp declares normals, tangents and binormals uint4 and decodes them
// itself: packed 10_11_11 (SPEC_CONSTANT_R11G11B10_NORMAL) or float bits.
bool IsRawUsage(uint32_t usage) { return usage == 3 || usage == 6 || usage == 7; }

// Permutation de composantes d'un element k_8_8_8_8 (valeur de « dwords » de half_swaps, bit 16 = permutation, 3 bits par destination : composante
// source 0..3 de l'octet hote, 7 = inchangee). Cause generique (Trials Fusion, mesuree 21/12) : D3D reecrit a l'edition de liens le swizzle de
// destination du vfetch dans le microcode en memoire invitee (VS A51D58E9 : xyzw -> zyxw ; terrain 828C5362 : kkzw -> kkxw ; paires de demi-mots
// des k_16_16* : xyzw -> yxwz, deja compensees par les echanges de demi-mots ci-dessous), alors que xenosrecomp traduit le microcode du CONTENEUR
// (swizzle d'origine). Le materiel lit r[i] = brut[swizzle_execution(i)] ; le shader traduit lit r[i] = entree[swizzle_conteneur(i)] : l'entree
// hote doit donc valoir entree[swizzle_conteneur(i)] = brut[swizzle_execution(i)]. DASH_NGPU_NOVTXSWZ=1 = ancien comportement.
constexpr uint32_t kComponentPermutation = 0x10000;

bool AuditEnabled() {
  static const bool on = getenv("DASH_NGPU_AUDIT") != nullptr;
  return on;
}

RenderFormat RawVertexFormat(uint32_t format) {
  using namespace xenos;
  switch (format) {
    case k_10_11_11: return RenderFormat::R32_UINT;
    case k_8_8_8_8: return RenderFormat::R32_UINT;  // packed to 10_11_11 (see Draw)
    case k_2_10_10_10: return RenderFormat::R32_UINT;  // idem (normales et tangentes de Trials Fusion)
    case k_11_11_10: case k_16_16: case k_16_16_16_16: return RenderFormat::R32_UINT;  // idem (vertex_convert.h)
    case k_32_FLOAT: return RenderFormat::R32_UINT;
    case k_32_32_FLOAT: return RenderFormat::R32G32_UINT;
    case k_32_32_32_FLOAT: return RenderFormat::R32G32B32_UINT;
    case k_32_32_32_32_FLOAT: return RenderFormat::R32G32B32A32_UINT;
    // Half floats, converted by XenosRecomp with SPEC_CONSTANT_HALF_NORMAL.
    case k_16_16_FLOAT: return RenderFormat::R16G16_UINT;
    case k_16_16_16_16_FLOAT: return RenderFormat::R16G16B16A16_UINT;
    default: return RenderFormat::UNKNOWN;
  }
}

// Element with no exact host format, read as 4 x 32 bits from a stream of its own (vertex_convert.h, Widen). In a rectangle list, every packed
// format: the 4th vertex is v1 + v2 - v0 on decoded values. 32-bit integers are converted in place, exponent included.
bool NeedsWideVertex(const xenos::VertexFetchInstruction& fetch, uint32_t usage, bool rects) {
  using namespace xenos;
  switch (fetch.format) {
    case k_32: case k_32_32: case k_32_32_32_32: return usage == 2 && fetch.exp_adjust;
    case k_32_FLOAT: case k_32_32_FLOAT: case k_32_32_32_FLOAT: case k_32_32_32_32_FLOAT: return fetch.exp_adjust || usage == 2;
    case k_10_11_11: case k_11_11_10: return true;
    case k_8_8_8_8: return fetch.exp_adjust || (rects && usage != 2);
    case k_2_10_10_10: case k_16_16: case k_16_16_16_16: case k_16_16_FLOAT: case k_16_16_16_16_FLOAT:
      return fetch.exp_adjust || rects || usage == 2;  // BLENDINDICES: the shader input is uint4
    default: return false;
  }
}

RenderFormat VertexFormat(const xenos::VertexFetchInstruction& fetch, uint32_t usage) {
  using namespace xenos;
  const bool s = fetch.is_signed, i = fetch.is_integer;
  switch (fetch.format) {
    case k_8_8_8_8:
      if (usage == 2) {  // BLENDINDICES: uint4
        return s ? RenderFormat::R8G8B8A8_SINT : RenderFormat::R8G8B8A8_UINT;
      }
      // Integer components feed float4 inputs as their values (scaled).
      return i ? (s ? RenderFormat::R8G8B8A8_SSCALED : RenderFormat::R8G8B8A8_USCALED)
               : (s ? RenderFormat::R8G8B8A8_SNORM : RenderFormat::R8G8B8A8_UNORM);
    case k_16_16:
      return i ? (s ? RenderFormat::R16G16_SSCALED : RenderFormat::R16G16_USCALED)
               : (s ? RenderFormat::R16G16_SNORM : RenderFormat::R16G16_UNORM);
    case k_16_16_16_16:
      return i ? (s ? RenderFormat::R16G16B16A16_SSCALED : RenderFormat::R16G16B16A16_USCALED)
               : (s ? RenderFormat::R16G16B16A16_SNORM : RenderFormat::R16G16B16A16_UNORM);
    case k_2_10_10_10:
      return i ? (s ? RenderFormat::A2B10G10R10_SSCALED : RenderFormat::A2B10G10R10_USCALED)
               : (s ? RenderFormat::A2B10G10R10_SNORM : RenderFormat::A2B10G10R10_UNORM);
    case k_16_16_FLOAT: return RenderFormat::R16G16_FLOAT;
    case k_16_16_16_16_FLOAT: return RenderFormat::R16G16B16A16_FLOAT;
    case k_32: return usage != 2 ? RenderFormat::R32_FLOAT : s ? RenderFormat::R32_SINT : RenderFormat::R32_UINT;
    case k_32_32: return usage != 2 ? RenderFormat::R32G32_FLOAT : s ? RenderFormat::R32G32_SINT : RenderFormat::R32G32_UINT;
    case k_32_32_32_32:
      return usage != 2 ? RenderFormat::R32G32B32A32_FLOAT : s ? RenderFormat::R32G32B32A32_SINT : RenderFormat::R32G32B32A32_UINT;
    case k_32_FLOAT: return RenderFormat::R32_FLOAT;
    case k_32_32_FLOAT: return RenderFormat::R32G32_FLOAT;
    case k_32_32_32_32_FLOAT: return RenderFormat::R32G32B32A32_FLOAT;
    case k_32_32_32_FLOAT: return RenderFormat::R32G32B32_FLOAT;
    default: return RenderFormat::UNKNOWN;
  }
}

RenderFormat TextureFormat(const xenos::TextureFetch& t) {
  using namespace xenos;
  const bool s = t.is_signed;
  switch (BaseTextureFormat(t.format)) {
    case kTex_5_6_5: case kTex_4_4_4_4: case kTex_DXT3A: return RenderFormat::R8G8B8A8_UNORM;  // etendus au chargement (ExpandPacked)
    case kTex_6_5_5: case kTex_Cr_Y1_Cb_Y0_REP: case kTex_Y1_Cr_Y0_Cb_REP: return RenderFormat::R8G8B8A8_UNORM;  // idem
    case kTex_2_10_10_10: case kTex_10_11_11: case kTex_11_11_10:  // idem
      return s ? RenderFormat::R16G16B16A16_SNORM : RenderFormat::R16G16B16A16_UNORM;
    case kTex_CTX1: return RenderFormat::R8G8_UNORM;                       // idem
    case kTex_32_32_32_FLOAT: return RenderFormat::R32G32B32A32_FLOAT;     // idem
    case kTex_24_8: case kTex_24_8_FLOAT: return RenderFormat::R32_FLOAT;  // idem : la profondeur
    case kTex_DXN: return s ? RenderFormat::BC5_SNORM : RenderFormat::BC5_UNORM;
    case kTex_8: return s ? RenderFormat::R8_SNORM : RenderFormat::R8_UNORM;
    case kTex_8_8: return s ? RenderFormat::R8G8_SNORM : RenderFormat::R8G8_UNORM;
    case kTex_8_8_8_8: return s ? RenderFormat::R8G8B8A8_SNORM : RenderFormat::R8G8B8A8_UNORM;
    case kTex_DXT1: return RenderFormat::BC1_UNORM;
    case kTex_DXT2_3: return RenderFormat::BC2_UNORM;
    case kTex_DXT4_5: return RenderFormat::BC3_UNORM;
    case kTex_16: return s ? RenderFormat::R16_SNORM : RenderFormat::R16_UNORM;  // images de profondeur de la NUI (Kinect)
    case kTex_16_FLOAT: return RenderFormat::R16_FLOAT;
    case kTex_16_16: return s ? RenderFormat::R16G16_SNORM : RenderFormat::R16G16_UNORM;
    case kTex_16_16_16_16: return s ? RenderFormat::R16G16B16A16_SNORM : RenderFormat::R16G16B16A16_UNORM;
    case kTex_16_16_FLOAT: return RenderFormat::R16G16_FLOAT;
    case kTex_16_16_16_16_FLOAT: return RenderFormat::R16G16B16A16_FLOAT;
    case kTex_32_FLOAT: return RenderFormat::R32_FLOAT;
    case kTex_32_32_FLOAT: return RenderFormat::R32G32_FLOAT;
    case kTex_32_32_32_32_FLOAT: return RenderFormat::R32G32B32A32_FLOAT;
    case kTex_1_5_5_5: return RenderFormat::R8G8B8A8_UNORM;  // etendu au chargement (Expand1555)
    case kTex_DXT5A: return RenderFormat::R8_UNORM;  // décompressé au chargement (ExpandDXT5A)
    case kTex_DXT3A_AS_1_1_1_1: return RenderFormat::R8G8B8A8_UNORM;  // décompressé au chargement (ExpandDXT3AAs1111)
    default: return RenderFormat::UNKNOWN;
  }
}

// Composantes lues par le shader (bit 0 = x) dont le signe est gamma, apres la permutation de la fetch constant.
static uint32_t GammaComponents(const xenos::TextureFetch& t) {
  static const bool off = getenv("DASH_NGPU_NOTEXGAMMA") != nullptr;  // comparaison A/B
  return off || t.is_integer ? 0 : xenos::SignComponents(t, 3);
}

// Bits de l'indice de descripteur (XE_HEAP_INDEX, shader_common.h) pour les signes hors gamma : biaise (2x - 1), ou signe dans une texture
// au signe melange, dont `offset_bytes` donne les octets ranges decales de 128. Sans eux une composante signee est lue de 0 a 1.
static uint32_t SignBits(const xenos::TextureFetch& t, uint32_t offset_bytes) {
  static const bool off = getenv("DASH_NGPU_NOTEXSIGN") != nullptr;  // comparaison A/B
  if (off || t.is_integer || !t.signs) return 0;
  return xenos::SignComponents(t, 2) << XE_BIASED_COMPONENTS_SHIFT | (offset_bytes ? xenos::SignComponents(t, 1) << XE_SIGNED_COMPONENTS_SHIFT : 0u);
}

// Texture lue en entiers (num_format 1) ou mise a l'echelle (exp_adjust) : formats 8/16 bits sans equivalent hote direct, convertis
// au chargement en flottants 32 bits (valeur entiere brute, ou normalisee, fois 2^exp_adjust). Passe de classification de dashnui :
// profondeur 16_16_16_16 en entiers (etiquette du joueur dans les bits bas), 01017690 = exp_adjust 11.
struct ScaledTexture {
  uint32_t components = 0;  // 0 : pas de conversion
  uint32_t bits = 0;        // 8 ou 16 par composante
  bool half = false;        // hote en demi-flottants (k_1_5_5_5 entier : valeurs 0..31 exactes, 8 octets par texel au lieu de 16)
};
static ScaledTexture TextureScaling(const xenos::TextureFetch& t) {
  static const bool kOff1555Int = getenv("DASH_NGPU_NO1555INT") != nullptr;  // diagnostic / A-B : ancien chargement normalise des k_1_5_5_5 entiers
  switch (t.format) {  // entiers 32 bits : aucun format hote normalise, toujours convertis
    case xenos::kTex_32: return {1, 32};
    case xenos::kTex_32_32: return {2, 32};
    case xenos::kTex_32_32_32_32: return {4, 32};
  }
  if (!t.is_integer && !t.exp_adjust) return {};
  switch (t.format) {
    case xenos::kTex_8: return {1, 8};
    case xenos::kTex_8_8: return {2, 8};
    case xenos::kTex_8_8_8_8: return {4, 8};
    case xenos::kTex_16: return {1, 16};
    case xenos::kTex_16_16: return {2, 16};
    case xenos::kTex_16_16_16_16: return {4, 16};
    case xenos::kTex_1_5_5_5: return t.is_integer && !kOff1555Int ? ScaledTexture{4, 16, true} : ScaledTexture{};  // champs bruts 0..31 (table de pages de memoire virtuelle de Trials Fusion), voir Expand1555Integer
    default: return {};
  }
}
// Blanc de bordure dans l'echelle hote de la texture : 1.0 normalise vaut le maximum entier d'une texture lue en entiers
// (profondeur k_16 du squelette Kinect : hors de l'image = 65535, tres loin ; 1 = tout pres, joueur jamais trouve).
static float BorderWhite(const xenos::TextureFetch& t) {
  const ScaledTexture s = TextureScaling(t);
  if (!s.components) return 1.0f;
  if (s.half) return 31.0f;
  return std::ldexp(t.is_integer ? float((uint64_t(1) << (s.bits - (t.is_signed ? 1 : 0))) - 1) : 1.0f, t.exp_adjust);
}
static RenderFormat ScaledFormat(const ScaledTexture& s) {
  if (s.half) return RenderFormat::R16G16B16A16_FLOAT;
  return s.components == 1 ? RenderFormat::R32_FLOAT : s.components == 2 ? RenderFormat::R32G32_FLOAT : RenderFormat::R32G32B32A32_FLOAT;
}
// count composantes (ordre hote, apres permutation d'octets) -> flottants. Le type est choisi hors de la boucle (le compilateur
// la vectorise) et les tranches sont reparties entre les fils : c'etait le premier poste des textures de dashnui.
template <typename T, bool Integer>
static void ConvertRange(const uint8_t* in, size_t begin, size_t end, float scale, float* out) {
  constexpr float kMax = float(std::numeric_limits<T>::max());
  for (size_t i = begin; i < end; ++i) {
    T raw;
    std::memcpy(&raw, in + sizeof(T) * i, sizeof(T));
    float v = float(raw);
    if constexpr (!Integer) {
      v /= kMax;
      if constexpr (std::is_signed_v<T>) v = v < -1.0f ? -1.0f : v;
    }
    out[i] = v * scale;
  }
}
static void ConvertScaled(const xenos::TextureFetch& t, const ScaledTexture& s, const uint8_t* in, size_t count, float* out) {
  const float scale = std::ldexp(1.0f, t.exp_adjust);
  using Fn = void (*)(const uint8_t*, size_t, size_t, float, float*);
  const Fn fn = s.bits == 8
                    ? (t.is_signed ? (t.is_integer ? ConvertRange<int8_t, true> : ConvertRange<int8_t, false>)
                                   : (t.is_integer ? ConvertRange<uint8_t, true> : ConvertRange<uint8_t, false>))
                    : s.bits == 16
                    ? (t.is_signed ? (t.is_integer ? ConvertRange<int16_t, true> : ConvertRange<int16_t, false>)
                                   : (t.is_integer ? ConvertRange<uint16_t, true> : ConvertRange<uint16_t, false>))
                    : (t.is_signed ? (t.is_integer ? ConvertRange<int32_t, true> : ConvertRange<int32_t, false>)
                                   : (t.is_integer ? ConvertRange<uint32_t, true> : ConvertRange<uint32_t, false>));
  constexpr size_t kBlock = 4096;
  ngpu_core::ParallelRows(uint32_t((count + kBlock - 1) / kBlock), 4, [&](uint32_t b0, uint32_t b1) {
    fn(in, size_t(b0) * kBlock, std::min(size_t(b1) * kBlock, count), scale, out);
  });
}

// EDRAM color formats (RB_COLOR_INFO) as host render target formats. 16_16
// and 16_16_16_16 hold -32..32 in EDRAM, kept as floats here.
RenderFormat SurfaceFormat(uint32_t color_format) {
  switch (color_format) {
    case 0: case 1: return RenderFormat::R8G8B8A8_UNORM;  // 8_8_8_8 (_GAMMA)
    case 4: case 6: return RenderFormat::R16G16_FLOAT;
    case 5: case 7: case 2: case 3: case 10: case 12: return RenderFormat::R16G16B16A16_FLOAT;
    case 14: return RenderFormat::R32_FLOAT;
    case 15: return RenderFormat::R32G32_FLOAT;
    default: return RenderFormat::R8G8B8A8_UNORM;
  }
}

// The fetch constant's swizzle (3 bits per destination component: 0-3 source
// component, 4 zero, 5 one) as a view component mapping.
RenderComponentMapping SwizzleMapping(uint32_t swizzle) {
  RenderSwizzle components[4];
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t select = (swizzle >> (3 * c)) & 7;
    components[c] = select < 4 ? RenderSwizzle(uint32_t(RenderSwizzle::R) + select)
                               : select == 4 ? RenderSwizzle::ZERO : RenderSwizzle::ONE;
  }
  return RenderComponentMapping(components[0], components[1], components[2], components[3]);
}

RenderBlend BlendFactor(uint32_t factor) {
  switch (factor) {
    case 0: return RenderBlend::ZERO;
    case 1: return RenderBlend::ONE;
    case 4: return RenderBlend::SRC_COLOR;
    case 5: return RenderBlend::INV_SRC_COLOR;
    case 6: return RenderBlend::SRC_ALPHA;
    case 7: return RenderBlend::INV_SRC_ALPHA;
    case 8: return RenderBlend::DEST_COLOR;
    case 9: return RenderBlend::INV_DEST_COLOR;
    case 10: return RenderBlend::DEST_ALPHA;
    case 11: return RenderBlend::INV_DEST_ALPHA;
    case 12: return RenderBlend::BLEND_FACTOR;
    case 13: return RenderBlend::INV_BLEND_FACTOR;
    case 14: return RenderBlend::CONSTANT_ALPHA;
    case 15: return RenderBlend::INV_CONSTANT_ALPHA;
    case 16: return RenderBlend::SRC_ALPHA_SAT;
    default: return RenderBlend::ONE;
  }
}

RenderBlendOperation BlendOp(uint32_t op) {
  switch (op) {
    case 1: return RenderBlendOperation::SUBTRACT;
    case 2: return RenderBlendOperation::MIN;
    case 3: return RenderBlendOperation::MAX;
    case 4: return RenderBlendOperation::REV_SUBTRACT;
    default: return RenderBlendOperation::ADD;
  }
}

void CopySwapped32(uint8_t* dst, const uint8_t* src, size_t bytes) {
  for (size_t i = 0; i < bytes; i += 4) {
    const uint32_t value = xenos::LoadBE32(src + i);
    std::memcpy(dst + i, &value, 4);
  }
}

// Colour of a raw 32-bit EDRAM word read through a colour target of the given format (RB_COLOR_INFO bits 16-19). False: 64 bpp or
// 8_8_8_8 (the caller's 8_8_8_8 reading stays).
bool DecodeEdramWord(uint32_t format, uint32_t word, float out[4]) {
  auto set = [&](float r, float g, float b, float a) { out[0] = r, out[1] = g, out[2] = b, out[3] = a; return true; };
  // Unsigned small float of a 7e3 component, IEEE half.
  auto float7e3 = [](uint32_t v) {
    const uint32_t e = (v >> 7) & 7, m = v & 127;
    return e ? std::ldexp(float(m | 128), int(e) - 10) : std::ldexp(float(m), -9);
  };
  auto half = [](uint32_t v) {
    const uint32_t e = (v >> 10) & 31, m = v & 1023;
    const float f = e ? std::ldexp(float(m | 1024), int(e) - 25) : std::ldexp(float(m), -24);
    return (v & 0x8000) ? -f : f;
  };
  switch (format) {
    case 2: case 10:  // 2_10_10_10
      return set(float(word & 1023) / 1023.0f, float((word >> 10) & 1023) / 1023.0f, float((word >> 20) & 1023) / 1023.0f, float(word >> 30) / 3.0f);
    case 3: case 12:  // 2_10_10_10_FLOAT
      return set(float7e3(word & 1023), float7e3((word >> 10) & 1023), float7e3((word >> 20) & 1023), float(word >> 30) / 3.0f);
    case 4:  // 16_16 fixed, -32..32
      return set(std::max(float(int16_t(word)) / 32767.0f, -1.0f) * 32.0f, std::max(float(int16_t(word >> 16)) / 32767.0f, -1.0f) * 32.0f, 0.0f, 0.0f);
    case 6:  // 16_16_FLOAT
      return set(half(word & 0xFFFF), half(word >> 16), 0.0f, 0.0f);
    case 14:  // 32_FLOAT
      return set(std::bit_cast<float>(word), 0.0f, 0.0f, 0.0f);
    default: return false;
  }
}
bool Is64BppColor(uint32_t format) { return format == 5 || format == 7 || format == 15; }

// Clear values of a copy read from RB_DEPTH_CLEAR (24 bits of depth, D24S8 or D24FS8, then stencil) and RB_COLOR_CLEAR (the raw
// EDRAM word of the copied target, decoded as its format). 64 bpp targets keep the 8_8_8_8 reading already set.
void PackedClearValues(const xenos::DeviceState& state, uint32_t color_target, ClearCall& clear) {
  const uint32_t depth = state.Reg(0x231D);  // RB_DEPTH_CLEAR
  const bool float24 = (state.Reg(xenos::reg::RB_DEPTH_INFO) >> 16) & 1;
  clear.depth = std::min(float24 ? xenos::Depth20e4(depth >> 8) : float(depth >> 8) / 16777215.0f, 1.0f);
  clear.stencil = depth & 0xFF;
  const uint32_t format = (state.Reg(color_target ? 0x2002 + color_target : xenos::reg::RB_COLOR_INFO) >> 16) & 0xF;
  const uint32_t word = state.Reg(0x231E);  // RB_COLOR_CLEAR
  DecodeEdramWord(format, word, clear.color);
  if (!Is64BppColor(format)) {
    clear.edram_word = word;
    clear.has_edram_word = true;
  }
}

}  // namespace

bool Renderer::Initialize(RenderDevice* device, const uint8_t* physical,
                          std::function<const uint8_t*(uint64_t key)> container, ShaderProvider* shaders,
                          WriteWatcher* watcher, const Profile& profile) {
  device_ = device;
  watcher_ = watcher;
  physical_ = physical;
  container_ = std::move(container);
  shader_provider_ = shaders;
  profile_ = profile;
  if (!shader_provider_) return false;
  queue_ = device_->createCommandQueue(RenderCommandListType::DIRECT);
  for (Frame& frame : frames_) {
    frame.commands = queue_->createCommandList();
    frame.fence = device_->createCommandFence();
    frame.upload = device_->createBuffer(RenderBufferDesc::UploadBuffer(
        kUploadSize, RenderBufferFlag::CONSTANT | RenderBufferFlag::VERTEX | RenderBufferFlag::INDEX));
    // Persistently mapped: VMA counts maps on 8 bits, so never map again.
    frame.upload_memory = static_cast<uint8_t*>(frame.upload->map());
  }
  commands_ = frames_[0].commands.get();
  UseUploadBuffer(frames_[0].upload.get(), frames_[0].upload_memory, kUploadSize);

  // Bindless heaps and pipeline layout as Unleashed sets them up: 2D, 3D and
  // cube texture heaps, a sampler heap, and 24 bytes of push constants (the
  // vertex, pixel and shared constant buffer addresses).
  RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureHeapSize);
  textures.end(true, kTextureHeapSize);
  RenderDescriptorSetBuilder samplers;
  samplers.begin();
  samplers.addSampler(0, kSamplerHeapSize);
  samplers.end(true, kSamplerHeapSize);
  texture_2d_set_ = textures.create(device_);
  texture_3d_set_ = textures.create(device_);
  texture_cube_set_ = textures.create(device_);
  sampler_set_ = samplers.create(device_);
  RenderPipelineLayoutBuilder layout;
  layout.begin(false, true);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(textures);
  layout.addDescriptorSet(samplers);
  layout.addPushConstant(0, 4, 24, RenderShaderStageFlag::VERTEX | RenderShaderStageFlag::PIXEL);
  layout.end();
  layout_ = layout.create(device_);
  RenderPipelineLayoutBuilder resolveLayout;
  resolveLayout.begin(false, false);
  resolveLayout.addDescriptorSet(textures);
  resolveLayout.addPushConstant(0, 0, sizeof(ResolvePushConstants), RenderShaderStageFlag::PIXEL);
  resolveLayout.end();
  resolve_layout_ = resolveLayout.create(device_);
  resolve_vs_ = device_->createShader(k_resolve_vs, sizeof(k_resolve_vs), "VSMain", RenderShaderFormat::SPIRV);
  resolve_ps_ = device_->createShader(k_resolve_ps, sizeof(k_resolve_ps), "PSMain", RenderShaderFormat::SPIRV);
  pack_ps_ = device_->createShader(k_pack_ps, sizeof(k_pack_ps), "PSPack", RenderShaderFormat::SPIRV);


  // Index 0 of each heap: 1x1 white textures; sampler 0: linear wrap.
  null_2d_ = device_->createTexture(RenderTextureDesc::Texture2D(1, 1, 1, RenderFormat::R8G8B8A8_UNORM));
  null_3d_ = device_->createTexture(RenderTextureDesc::Texture3D(1, 1, 1, 1, RenderFormat::R8G8B8A8_UNORM));
  null_cube_ = device_->createTexture(RenderTextureDesc::Texture(
      RenderTextureDimension::TEXTURE_2D, 1, 1, 1, 1, 6, RenderFormat::R8G8B8A8_UNORM, RenderTextureFlag::CUBE));
  RenderTextureViewDesc cubeView;
  cubeView.format = RenderFormat::R8G8B8A8_UNORM;
  cubeView.dimension = RenderTextureViewDimension::TEXTURE_CUBE;
  cubeView.mipLevels = 1;
  null_cube_view_ = null_cube_->createTextureView(cubeView);
  samplers_.push_back(device_->createSampler(RenderSamplerDesc()));
  sampler_set_->setSampler(0, samplers_.back().get());

  commands_->begin();
  const uint32_t white = 0xFFFFFFFF;
  const uint64_t whiteOffset = Allocate(&white, 4, 512);
  for (RenderTexture* texture : {null_2d_.get(), null_3d_.get(), null_cube_.get()}) {
    Transition(texture, RenderTextureLayout::COPY_DEST);
    for (uint32_t slice = 0; slice < (texture == null_cube_.get() ? 6u : 1u); ++slice) {
      commands_->copyTextureRegion(
          RenderTextureCopyLocation::Subresource(texture, 0, slice),
          RenderTextureCopyLocation::PlacedFootprint(upload_, RenderFormat::R8G8B8A8_UNORM, 1, 1, 1,
                                                     64, whiteOffset));
    }
    Transition(texture, RenderTextureLayout::SHADER_READ);
  }
  texture_2d_set_->setTexture(0, null_2d_.get(), RenderTextureLayout::SHADER_READ);
  texture_3d_set_->setTexture(0, null_3d_.get(), RenderTextureLayout::SHADER_READ);
  texture_cube_set_->setTexture(0, null_cube_.get(), RenderTextureLayout::SHADER_READ, null_cube_view_.get());
  commands_->end();
  const RenderCommandList* lists[] = {commands_};
  queue_->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, frames_[0].fence.get());
  queue_->waitForCommandFence(frames_[0].fence.get());
  upload_offset_ = 0;
  return true;
}

void Renderer::UseUploadBuffer(RenderBuffer* buffer, uint8_t* memory, uint64_t size) {
  upload_ = buffer;
  upload_memory_ = memory;
  upload_address_ = buffer->getDeviceAddress();
  upload_size_ = size;
  upload_offset_ = 0;
  // Un tampon repris est reecrit : les constantes qu'il portait ne sont plus reutilisables (meme pointeur apres une image sans dessin).
  vs_constants_.upload = ps_constants_.upload = nullptr;
}

void Renderer::WaitFrame(Frame& frame) {
  if (!frame.pending) return;
  const auto wait_start = std::chrono::steady_clock::now();
  queue_->waitForCommandFence(frame.fence.get());
  timings_.gpu_wait_ms +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wait_start).count();
  frame.pending = false;
  frame.retired_framebuffers.clear();
  frame.retired_buffers.clear();
  frame.retired_views.clear();
  frame.retired_textures.clear();
  for (const auto& [dimension, index] : frame.retired_slots) free_slots_[dimension - 1].push_back(index);
  frame.retired_slots.clear();
}

uint32_t Renderer::AllocateSlot(uint32_t dimension) {
  std::vector<uint32_t>& free = free_slots_[dimension - 1];
  if (!free.empty()) {
    const uint32_t index = free.back();
    free.pop_back();
    return index;
  }
  uint32_t& next = dimension == 2 ? next_3d_ : dimension == 3 ? next_cube_ : next_2d_;
  if (next >= kTextureHeapSize) {
    ++stats_["texture heap full"];
    return 0;  // the null texture
  }
  return next++;
}

void Renderer::WriteSlot(uint32_t dimension, uint32_t& index, const RenderTexture* texture, const RenderTextureView* view) {
  if (!index) index = AllocateSlot(dimension);
  if (!index) return;  // heap full: slot 0 stays the null texture for every other draw
  RenderDescriptorSet* set = dimension == 2 ? texture_3d_set_.get() : dimension == 3 ? texture_cube_set_.get() : texture_2d_set_.get();
  set->setTexture(index, texture, RenderTextureLayout::SHADER_READ, view);
}

void Renderer::WaitIdle() {
  for (Frame& frame : frames_) WaitFrame(frame);
}

uint64_t Renderer::Allocate(const void* data, uint64_t size, uint64_t alignment) {
  upload_offset_ = (upload_offset_ + alignment - 1) & ~(alignment - 1);
  if (upload_offset_ + size > upload_size_) {
    // Full (texture streaming): continue in an overflow buffer that lives
    // until this frame completes.
    ++stats_["upload overflow buffers"];
    ++overflow_buffers_;
    const uint64_t overflowSize = std::max<uint64_t>(kUploadSize, size + alignment);
    auto overflow = device_->createBuffer(RenderBufferDesc::UploadBuffer(
        overflowSize, RenderBufferFlag::CONSTANT | RenderBufferFlag::VERTEX | RenderBufferFlag::INDEX));
    UseUploadBuffer(overflow.get(), static_cast<uint8_t*>(overflow->map()), overflowSize);
    retired_buffers_.push_back(std::move(overflow));
  }
  const uint64_t at = upload_offset_;
  if (data) std::memcpy(upload_memory_ + at, data, size);
  upload_offset_ += size;
  return at;
}

void Renderer::Transition(RenderTexture* texture, RenderTextureLayout layout) {
  RenderTextureLayout& current = layouts_[texture];
  if (current == layout) return;
  current = layout;
  RenderTextureBarrier barrier(texture, layout);
  commands_->barriers(RenderBarrierStage::GRAPHICS | RenderBarrierStage::COPY, nullptr, 0, &barrier, 1);
}

void Renderer::SetTargets(RenderTexture* color, RenderTexture* depth) {
  Transition(color, RenderTextureLayout::COLOR_WRITE);
  if (depth) Transition(depth, RenderTextureLayout::DEPTH_WRITE);
  if (!mrt_bound_ && current_targets_ == std::make_pair(color, depth)) return;
  auto& framebuffer = framebuffers_[{color, depth}];
  if (!framebuffer) {
    const RenderTexture* attachments[] = {color};
    framebuffer = device_->createFramebuffer(RenderFramebufferDesc(attachments, 1, depth));
  }
  commands_->setFramebuffer(framebuffer.get());
  current_targets_ = {color, depth};
  mrt_bound_ = false;
}

void Renderer::SetTargetsMrt(RenderTexture* const* colors, uint32_t count, RenderTexture* depth) {
  std::array<RenderTexture*, 5> key{};
  for (uint32_t i = 0; i < count && i < 4; ++i) {
    key[i] = colors[i];
    Transition(colors[i], RenderTextureLayout::COLOR_WRITE);
  }
  key[4] = depth;
  if (depth) Transition(depth, RenderTextureLayout::DEPTH_WRITE);
  if (mrt_bound_ && mrt_targets_ == key && current_targets_ == std::make_pair(colors[0], depth)) return;
  auto& framebuffer = mrt_framebuffers_[key];
  if (!framebuffer) {
    const RenderTexture* attachments[4] = {};
    for (uint32_t i = 0; i < count && i < 4; ++i) attachments[i] = colors[i];
    framebuffer = device_->createFramebuffer(RenderFramebufferDesc(attachments, std::min(count, 4u), depth));
  }
  commands_->setFramebuffer(framebuffer.get());
  current_targets_ = {colors[0], depth};
  mrt_targets_ = key;
  mrt_bound_ = true;
}

void Renderer::SetMainLayout() {
  if (main_layout_bound_) return;
  bound_pipeline_ = nullptr;  // other passes bind their own state
  has_bound_viewport_ = has_bound_bias_ = false;
  commands_->setGraphicsPipelineLayout(layout_.get());
  commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
  commands_->setGraphicsDescriptorSet(texture_3d_set_.get(), 1);
  commands_->setGraphicsDescriptorSet(texture_cube_set_.get(), 2);
  commands_->setGraphicsDescriptorSet(sampler_set_.get(), 3);
  main_layout_bound_ = true;
}

static constexpr uint32_t kGpuProfPairs = 4096;

void Renderer::GpuProfBegin(uint64_t label) {
  GpuProf& p = gpuprof_[frame_];
  VkDevice dev = static_cast<VulkanDevice*>(device_)->vk;
  if (!p.pool) {
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = kGpuProfPairs * 2;
    VkQueryPool pool = VK_NULL_HANDLE;
    vkCreateQueryPool(dev, &info, nullptr, &pool);
    p.pool = pool;
    vkCmdResetQueryPool(static_cast<VulkanCommandList*>(commands_)->vk, pool, 0, kGpuProfPairs * 2);
  }
  if (p.count >= kGpuProfPairs * 2 - 2 || p.labels.size() * 2 != p.count) return;
  p.labels.push_back(label);
  vkCmdWriteTimestamp(static_cast<VulkanCommandList*>(commands_)->vk, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, static_cast<VkQueryPool>(p.pool), p.count++);
}

void Renderer::GpuProfEnd() {
  GpuProf& p = gpuprof_[frame_];
  if (!p.pool || p.count % 2 != 1) return;
  vkCmdWriteTimestamp(static_cast<VulkanCommandList*>(commands_)->vk, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, static_cast<VkQueryPool>(p.pool), p.count++);
}

// Appelee apres l'attente du fence de l'image `slot` : lit ses horodatages, cumule, remet le pool a zero (commande enregistree dans l'image qui commence).
void Renderer::GpuProfCollect(uint32_t slot) {
  GpuProf& p = gpuprof_[slot];
  if (!p.pool) return;
  VkDevice dev = static_cast<VulkanDevice*>(device_)->vk;
  if (p.count) {
    std::vector<uint64_t> t(p.count);
    if (vkGetQueryPoolResults(dev, static_cast<VkQueryPool>(p.pool), 0, p.count, t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
      const double period = static_cast<VulkanDevice*>(device_)->physicalDeviceProperties.limits.timestampPeriod * 1e-6;  // ms
      for (uint32_t i = 0; i + 1 < p.count; i += 2) {
        auto& total = gpuprof_total_[p.labels[i / 2]];
        total.first += double(t[i + 1] - t[i]) * period;
        ++total.second;
      }
    }
  }
  p.count = 0;
  p.labels.clear();
  vkCmdResetQueryPool(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VkQueryPool>(p.pool), 0, kGpuProfPairs * 2);
  if (slot == 0 && ++gpuprof_frames_ % 300 == 0) {
    std::vector<std::pair<double, uint64_t>> order;
    double sum = 0;
    for (auto& [label, v] : gpuprof_total_) { order.emplace_back(v.first, label); sum += v.first; }
    std::sort(order.rbegin(), order.rend());
    std::fprintf(stderr, "[gpuprof] %u images x2, GPU total %.2f ms/image (dessins/resolutions mesures)\n", gpuprof_frames_, sum / (gpuprof_frames_ * 2.0));
    for (size_t i = 0; i < order.size() && i < 14; ++i) {
      const auto& v = gpuprof_total_[order[i].second];
      std::fprintf(stderr, "[gpuprof]   %s %08X/%08X : %.2f ms/image, %.1f appels/image, %.3f ms/appel\n", order[i].second >> 63 ? "resolve" : "dessin ",
                   uint32_t(order[i].second >> 32 & 0x7FFFFFFF), uint32_t(order[i].second), order[i].first / (gpuprof_frames_ * 2.0),
                   v.second / (gpuprof_frames_ * 2.0), order[i].first / v.second);
    }
    gpuprof_total_.clear();
    gpuprof_frames_ = 0;
  }
}

static constexpr uint32_t kOcclusionQueries = 8192;

void Renderer::BeginOcclusionQuery(uint32_t key) {
  std::erase_if(occlusion_open_, [&](const OpenOcclusion& o) { return o.key == key; });
  Occlusion& o = occlusion_[frame_];
  if (!o.pool) {
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_OCCLUSION;
    info.queryCount = kOcclusionQueries;
    VkQueryPool pool = VK_NULL_HANDLE;
    if (vkCreateQueryPool(static_cast<VulkanDevice*>(device_)->vk, &info, nullptr, &pool) != VK_SUCCESS) return;
    o.pool = pool;
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(static_cast<VulkanDevice*>(device_)->physicalDevice, &features);
    occlusion_precise_ = features.occlusionQueryPrecise;   // plume active tout ce que le pilote propose
    auto* list = static_cast<VulkanCommandList*>(commands_);
    list->endActiveRenderPass();   // une remise a zero ne s'enregistre pas dans une passe ; le dessin suivant la rouvre
    vkCmdResetQueryPool(list->vk, pool, 0, kOcclusionQueries);
  }
  occlusion_open_.push_back({key, uint32_t(o.segments.size()), draws_requested_, draws_emitted_});
}

void Renderer::EndOcclusionQuery(uint32_t key, uint64_t id) {
  const auto it = std::find_if(occlusion_open_.begin(), occlusion_open_.end(), [&](const OpenOcclusion& o) { return o.key == key; });
  ++stats_["occlusion queries"];
  if (it == occlusion_open_.end()) {
    ++stats_["occlusion queries answered visible (no start in this frame)"];
    occlusion_ready_.push_back({id, ngpu_core::occlusion::kVisible});
    return;
  }
  const OpenOcclusion open = *it;
  occlusion_open_.erase(it);
  Occlusion& o = occlusion_[frame_];
  const uint64_t requested = draws_requested_ - open.requested, emitted = draws_emitted_ - open.emitted;
  if (occlusion_full_ || !requested || requested != emitted) {
    ++stats_[occlusion_full_ ? "occlusion queries answered visible (pool full)"
             : requested     ? "occlusion queries answered visible (a draw was not emitted)"
                             : "occlusion queries answered visible (no draw)"];
    occlusion_ready_.push_back({id, ngpu_core::occlusion::kVisible});
    return;
  }
  o.spans.push_back({id, open.first, uint32_t(o.segments.size())});
}

// L'image `slot` est terminee.
void Renderer::ReadOcclusion(uint32_t slot) {
  Occlusion& o = occlusion_[slot];
  if (o.spans.empty()) return;
  std::vector<uint64_t> counts(o.segments.size());
  const bool read = !counts.empty() && vkGetQueryPoolResults(static_cast<VulkanDevice*>(device_)->vk, static_cast<VkQueryPool>(o.pool), 0,
                                                             uint32_t(counts.size()), counts.size() * 8, counts.data(), 8,
                                                             VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
  for (const Occlusion::Span& span : o.spans) {
    double samples = read ? 0.0 : ngpu_core::occlusion::kVisible;
    for (uint32_t i = span.first; read && i < span.end; ++i)
      samples += ngpu_core::occlusion::GuestSamples(counts[i], o.segments[i].scale_x, o.segments[i].scale_y, o.segments[i].msaa);
    if (samples == 0.0) ++stats_["occlusion queries without a visible sample"];
    occlusion_ready_.push_back({span.id, uint32_t(std::min(samples, 2147483647.0))});
  }
  o.spans.clear();
}

void Renderer::TakeOcclusionResults(std::vector<OcclusionResult>& out) {
  for (uint32_t slot = 0; slot < kFramesInFlight; ++slot) {
    if (occlusion_[slot].spans.empty()) continue;
    // Terminee et deja attendue (WaitFrame), ou soumise et sa barriere levee. Jamais avant : la remise a zero est une commande de l'image.
    if (frames_[slot].pending &&
        vkGetFenceStatus(static_cast<VulkanDevice*>(device_)->vk, static_cast<VulkanCommandFence*>(frames_[slot].fence.get())->vk) != VK_SUCCESS)
      continue;
    ReadOcclusion(slot);
  }
  out.insert(out.end(), occlusion_ready_.begin(), occlusion_ready_.end());
  occlusion_ready_.clear();
}

void Renderer::BeginFrame() {
  ++frame_number_;
  if (const char* trigger = std::getenv("DASH_NGPU_RESOLVEDUMP_FILE"); trigger && ::unlink(trigger) == 0) {  // diagnostic
    dump_frame_ = frame_number_;
    dump_serial_ = 0;
  }
  // DASH_NGPU_RESOLVEDUMP_FRAME=<image> : meme vidage pour une image connue d'avance (la 1re d'un titre, avant tout declencheur).
  if (static const char* n = std::getenv("DASH_NGPU_RESOLVEDUMP_FRAME"); n && frame_number_ == std::strtoull(n, nullptr, 10)) {
    dump_frame_ = frame_number_;
    dump_serial_ = 0;
  }
  ++texture_generation_;  // what the game wrote is looked at once a frame
  pm4_fetch_uploads_.Clear();
  world_draws_last_frame_ = std::exchange(world_draws_, 0);
  interface_cover_ = false;
  if (render_scale_ != requested_scale_ || render_wide_ != requested_wide_) {
    render_scale_ = requested_scale_;
    render_wide_ = requested_wide_;
    last_color_ = last_depth_ = nullptr;
  }
  last_edram_use_ = {};
  own_edram_use_ = {};
  TrimGuestCaches();
  LogMemory();
  Frame& frame = frames_[frame_];
  WaitFrame(frame);
  commands_ = frame.commands.get();
  frame.parts_used = 0;
  for (size_t i = 0; i < frame.export_fences_used; ++i) queue_->waitForCommandFence(frame.export_fences[i].get());  // et remise a zero
  frame.export_fences_used = 0;
  draws_since_submit_ = 0;
  UseUploadBuffer(frame.upload.get(), frame.upload_memory, kUploadSize);
  commands_->begin();
  if (static const bool prof = [] { const char* e = std::getenv("DASH_NGPU_GPUPROF"); return e && e[0] != '0'; }(); prof) {
    gpuprof_on_ = true;
    GpuProfCollect(frame_);
  }
  if (Occlusion& o = occlusion_[frame_]; o.pool) {
    ReadOcclusion(frame_);
    if (!o.segments.empty()) vkCmdResetQueryPool(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VkQueryPool>(o.pool), 0, uint32_t(o.segments.size()));
    o.segments.clear();
  }
  occlusion_full_ = false;
  occlusion_open_.clear();   // ouverte dans l'image d'avant : sa fin repondra « visible »
  current_targets_ = {};
  main_layout_bound_ = false;
}

Renderer::PresentBuffer* Renderer::AcquirePresentBuffer(uint32_t width, uint32_t height) {
  const auto free = [](const std::unique_ptr<PresentBuffer>& b) { return b->lease.use_count() == 1; };
  // The release of a lease by the thread that displays comes before what follows.
  PresentBuffer* found = nullptr;
  for (const auto& b : present_buffers_)
    if (!found && b->width == width && b->height == height && free(b)) found = b.get();
  std::atomic_thread_fence(std::memory_order_acquire);
  if (found) return found;
  std::erase_if(present_buffers_, [&](const auto& b) { return (b->width != width || b->height != height) && free(b); });
  auto made = std::make_unique<PresentBuffer>();
  made->width = width;
  made->height = height;
  const size_t bytes = size_t(width) * height * 4;
  if (present_import_) {
    auto* device = static_cast<VulkanDevice*>(device_);
    ngpu_host_memory::Import import;
    made->memory_bytes = bytes;
    made->memory = ngpu_host_memory::AllocatePages(made->memory_bytes);
    if (made->memory && ngpu_host_memory::ImportPages(device->physicalDevice, device->vk, made->memory.get(), made->memory_bytes,
                                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT, import)) {
      made->vk = import.buffer;
      made->pixels = static_cast<const uint32_t*>(made->memory.get());
      made->release = [vk = device->vk, import]() mutable { ngpu_host_memory::Release(vk, import); };
    } else {
      made->memory.reset();
      made->memory_bytes = 0;
      present_import_ = false;
      std::fprintf(stderr, "[ngpu] presentation : memoire hote non importable, image copiee par le processeur\n");
    }
  }
  if (!made->vk) {
    made->readback = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(bytes));
    made->pixels = static_cast<const uint32_t*>(made->readback->map());
    made->vk = static_cast<VulkanBuffer*>(made->readback.get())->vk;
  }
  present_buffers_.push_back(std::move(made));
  return present_buffers_.back().get();
}

Renderer::PresentedImage Renderer::presented_image() const {
  if (!presented()) return {};
  const PresentBuffer& b = *presented_->present;
  return {b.pixels, b.width, b.height, presented_->present_lease, b.memory, b.memory_bytes};
}

void Renderer::EndFrame(uint32_t present_address) {
  FlushClears();
  Frame& frame = frames_[frame_];
  frame.present_ready = false;
  auto front = resolved_.find(present_address & 0xFFFFF000);
  if (present_address && front != resolved_.end() && front->second.texture) {
    // Pack the front buffer as A2B10G10R10 and read it back.
    Texture& source = front->second;
    if (gamma_ramp_dirty_) {
      gamma_ramp_dirty_ = false;
      if (gamma_texture_) {
        layouts_.erase(gamma_texture_.get());
        retired_textures_.push_back(std::move(gamma_texture_));
        retired_views_.push_back(std::move(gamma_view_));
      }
      gamma_texture_ = device_->createTexture(RenderTextureDesc::Texture(
          RenderTextureDimension::TEXTURE_2D, 256, 1, 1, 1, 1, RenderFormat::R32_UINT, RenderTextureFlag::NONE));
      Transition(gamma_texture_.get(), RenderTextureLayout::COPY_DEST);
      const uint64_t at = Allocate(gamma_ramp_.data(), sizeof(gamma_ramp_), 512);
      commands_->copyTextureRegion(RenderTextureCopyLocation::Subresource(gamma_texture_.get(), 0, 0),
                                   RenderTextureCopyLocation::PlacedFootprint(upload_, RenderFormat::R32_UINT, 256, 1,
                                                                              1, 256, at));
      Transition(gamma_texture_.get(), RenderTextureLayout::SHADER_READ);
      RenderTextureViewDesc view;
      view.format = RenderFormat::R32_UINT;
      view.dimension = RenderTextureViewDimension::TEXTURE_2D;
      view.mipLevels = 1;
      gamma_view_ = gamma_texture_->createTextureView(view);
      WriteSlot(1, gamma_index_, gamma_texture_.get(), gamma_view_.get());
    }
    if (!present_texture_ || present_width_ != source.width || present_height_ != source.height) {
      present_width_ = source.width;
      present_height_ = source.height;
      if (present_texture_) {
        for (auto it = framebuffers_.begin(); it != framebuffers_.end();) {
          if (it->first.first == present_texture_.get()) {
            retired_framebuffers_.push_back(std::move(it->second));
            it = framebuffers_.erase(it);
          } else {
            ++it;
          }
        }
        layouts_.erase(present_texture_.get());
        retired_textures_.push_back(std::move(present_texture_));
      }
      present_texture_ = device_->createTexture(
          RenderTextureDesc::ColorTarget(present_width_, present_height_, RenderFormat::R32_UINT));
    }
    frame.present_lease.reset();
    frame.present = AcquirePresentBuffer(present_width_, present_height_);
    frame.present_lease = frame.present->lease;
    Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
    SetTargets(present_texture_.get(), nullptr);
    auto& pipeline = pipelines_[uint64_t(RenderFormat::R32_UINT) | 1ull << 61];
    if (!pipeline) {
      RenderGraphicsPipelineDesc desc;
      desc.pipelineLayout = resolve_layout_.get();
      desc.vertexShader = resolve_vs_.get();
      desc.pixelShader = pack_ps_.get();
      desc.renderTargetFormat[0] = RenderFormat::R32_UINT;
      desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
      desc.renderTargetCount = 1;
      pipeline = device_->createGraphicsPipeline(desc);
    }
    commands_->setGraphicsPipelineLayout(resolve_layout_.get());
    commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
    main_layout_bound_ = false;
    commands_->setPipeline(pipeline.get());
    ResolvePushConstants push{source.index, 0, 1.0f, 0, 0, gamma_index_};
    commands_->setGraphicsPushConstants(0, &push);
    RenderViewport viewport(0.0f, 0.0f, float(present_width_), float(present_height_));
    RenderRect scissor(0, 0, int32_t(present_width_), int32_t(present_height_));
    commands_->setViewports(&viewport, 1);
    commands_->setScissors(&scissor, 1);
    commands_->drawInstanced(3, 1, 0, 0);
    Transition(present_texture_.get(), RenderTextureLayout::COPY_SOURCE);
    // plume has no texture-to-buffer copy.
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {present_width_, present_height_, 1};
    vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk,
                           static_cast<VulkanTexture*>(present_texture_.get())->vk,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           static_cast<VkBuffer>(frame.present->vk), 1, &region);
    VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    visible.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(static_cast<VulkanCommandList*>(commands_)->vk, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &visible,
                         0, nullptr, 0, nullptr);
    frame.present_ready = true;
  }
  commands_->end();
  const RenderCommandList* lists[] = {commands_};
  const auto submit_start = std::chrono::steady_clock::now();
  queue_->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, frame.fence.get());
  const double submit_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - submit_start).count();
  timings_.submit_ms += submit_ms;
  timings_.worst_submit_ms = std::max(timings_.worst_submit_ms, submit_ms);
  frame.pending = true;
  ++frame_serial_;
  // What this frame's commands use is released once it has completed.
  for (auto& b : retired_buffers_) frame.retired_buffers.push_back(std::move(b));
  for (auto& t : retired_textures_) frame.retired_textures.push_back(std::move(t));
  for (auto& v : retired_views_) frame.retired_views.push_back(std::move(v));
  frame.retired_slots.insert(frame.retired_slots.end(), retired_slots_.begin(), retired_slots_.end());
  retired_slots_.clear();
  for (auto& f : retired_framebuffers_) frame.retired_framebuffers.push_back(std::move(f));
  retired_buffers_.clear();
  retired_textures_.clear();
  retired_views_.clear();
  retired_framebuffers_.clear();
  // Let the GPU run this frame while the game records the next one: only
  // the previous frame has to be finished (its slot records next).
  frame_ = (frame_ + 1) % kFramesInFlight;
  timings_.worst_texture_frame_ms = std::max(timings_.worst_texture_frame_ms, texture_frame_ms_);
  timings_.worst_buffer_frame_ms = std::max(timings_.worst_buffer_frame_ms, buffer_frame_ms_);
  texture_frame_ms_ = buffer_frame_ms_ = 0.0;
  WaitFrame(frames_[frame_]);
  presented_ = &frames_[frame_];
  if (frame.present_ready) Pace();
}

void Renderer::SetGammaRamp(const uint32_t* entries) {
  if (std::memcmp(entries, gamma_ramp_.data(), sizeof(gamma_ramp_))) {
    std::memcpy(gamma_ramp_.data(), entries, sizeof(gamma_ramp_));
    gamma_ramp_dirty_ = true;
  }
}

void Renderer::LoadPipelineCache(const std::string& path) {
  pipeline_cache_path_ = path;
  std::vector<char> data;
  if (FILE* file = std::fopen(path.c_str(), "rb")) {
    std::fseek(file, 0, SEEK_END);
    data.resize(size_t(std::max(std::ftell(file), 0L)));
    std::fseek(file, 0, SEEK_SET);
    data.resize(std::fread(data.data(), 1, data.size(), file));
    std::fclose(file);
  }
  auto* device = static_cast<VulkanDevice*>(device_);
  VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  // The driver ignores data from another GPU or version.
  info.initialDataSize = data.size();
  info.pInitialData = data.data();
  if (vkCreatePipelineCache(device->vk, &info, nullptr, &device->pipelineCache) != VK_SUCCESS) {
    info.initialDataSize = 0;
    info.pInitialData = nullptr;
    vkCreatePipelineCache(device->vk, &info, nullptr, &device->pipelineCache);
  }
}

void Renderer::SavePipelineCache() {
  auto* device = static_cast<VulkanDevice*>(device_);
  if (pipeline_cache_path_.empty() || !unsaved_pipelines_ || !device->pipelineCache || pipeline_cache_saving_.exchange(true)) return;
  unsaved_pipelines_ = 0;
  std::thread([this, device] {
    size_t size = 0;
    vkGetPipelineCacheData(device->vk, device->pipelineCache, &size, nullptr);
    std::vector<char> data(size);
    if (vkGetPipelineCacheData(device->vk, device->pipelineCache, &size, data.data()) == VK_SUCCESS) {
      const std::string temporary = pipeline_cache_path_ + ".tmp";
      if (FILE* file = std::fopen(temporary.c_str(), "wb")) {
        const bool written = std::fwrite(data.data(), 1, size, file) == size;
        std::fclose(file);
        if (written) std::rename(temporary.c_str(), pipeline_cache_path_.c_str());
      }
    }
    pipeline_cache_saving_ = false;
  }).detach();
}

// One line every DASH_NGPU_PACING seconds (30, 0 = silent): what a player feels
// (slowest frame, frames over 50/100 ms) and what usually causes it.
void Renderer::Pace() {
  static const double period = [] {
    const char* e = std::getenv("DASH_NGPU_PACING");
    return e ? std::atof(e) : 30.0;
  }();
  const auto now = std::chrono::steady_clock::now();
  // Here, not in the title's swap hook: a PM4 title never reaches it and would recompile every pipeline at each launch.
  if (now - pipeline_cache_saved_ >= std::chrono::seconds(10)) {
    pipeline_cache_saved_ = now;
    SavePipelineCache();
  }
  if (pace_.start == std::chrono::steady_clock::time_point{}) {
    pace_.start = pace_.last = now;
    return;
  }
  const double ms = std::chrono::duration<double, std::milli>(now - pace_.last).count();
  pace_.last = now;
  if (ms > 2000.0) {  // nothing was presented (HUD closed, loading screen): not a hitch, out of the average
    ++pace_.pauses;
    pace_.start += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double, std::milli>(ms));
    return;
  }
  ++pace_.frames;
  pace_.worst_ms = std::max(pace_.worst_ms, ms);
  pace_.over_50 += ms > 50.0;
  pace_.over_100 += ms > 100.0;
  const double seconds = std::chrono::duration<double>(now - pace_.start).count();
  if (period <= 0.0 || seconds < period) return;
  const auto [pipelines, pipeline_ms] = TakePipelineStats();
  char line[256];
  std::snprintf(line, sizeof(line),
                "[ngpu] cadence %ux%u : %.1f images/s, la plus lente %.0f ms, %u > 50 ms, %u > 100 ms, %u pauses > 2 s ; "
                "%u pipelines compiles en %.0f ms",
                present_width_, present_height_, pace_.frames / seconds, pace_.worst_ms, pace_.over_50,
                pace_.over_100, pace_.pauses, pipelines, pipeline_ms);
  std::fprintf(stderr, "%s\n", line);
  if (pace_log_) pace_log_(line);
  pace_ = {now, now};
}

Renderer::Submitted Renderer::submitted() const {
  const Frame& frame = frames_[(frame_ + kFramesInFlight - 1) % kFramesInFlight];
  if (!frame.present_ready) return {};
  return {frame.fence.get(), frame.present->pixels, frame.present->width, frame.present->height};
}

void Renderer::WaitSubmitted(const Submitted& submitted) {
  // Not waitForCommandFence, which resets the fence the renderer thread will wait on.
  auto* fence = static_cast<const VulkanCommandFence*>(static_cast<const RenderCommandFence*>(submitted.fence));
  vkWaitForFences(fence->device->vk, 1, &fence->vk, VK_TRUE, UINT64_MAX);
}

Renderer::Shader* Renderer::GetShader(uint64_t key) {
  auto [it, inserted] = shaders_.try_emplace(key);
  Shader& info = it->second;
  if (inserted) {
    // The provider hands over the recompiled shader's SPIR-V (uncompressed).
    std::vector<uint8_t> spirv;
    if (!shader_provider_->Find(key, spirv)) return nullptr;
    // Diagnostic DASH_NGPU_SHADEROVR=<cle hex 16 chiffres>:<fichier.spv> : remplace le SPIR-V de ce shader (sonde de valeurs).
    if (const char* ovr = std::getenv("DASH_NGPU_SHADEROVR"); ovr && std::strlen(ovr) > 17 && std::strtoull(ovr, nullptr, 16) == key) {
      if (FILE* f = std::fopen(ovr + 17, "rb")) {
        std::vector<uint8_t> o(1 << 20);
        o.resize(std::fread(o.data(), 1, o.size(), f));
        std::fclose(f);
        if (!o.empty()) { spirv = std::move(o); fprintf(stderr, "[shaderovr] %016llX remplace (%zu octets)\n", (unsigned long long)key, spirv.size()); }
      }
    }
    // Diagnostic DASH_NGPU_SPVDUMP=<dossier> : ecrit le SPIR-V decode de chaque shader charge (<cle>.spv, a passer a spirv-dis).
    if (const char* dd = std::getenv("DASH_NGPU_SPVDUMP"); dd && *dd) {
      char path[512];
      std::snprintf(path, sizeof path, "%s/%016llX.spv", dd, (unsigned long long)key);
      if (FILE* f = std::fopen(path, "wb")) { std::fwrite(spirv.data(), 1, spirv.size(), f); std::fclose(f); }
    }
    info.valid = true;
    info.shader = device_->createShader(spirv.data(), spirv.size(), "main", RenderShaderFormat::SPIRV);
    // Constantes reellement lues (constant_extent.h). DASH_NGPU_FULLCONSTANTS=1 : 4 Ko par dessin, pour comparer.
    static const bool fullConstants = std::getenv("DASH_NGPU_FULLCONSTANTS") != nullptr;
    if (!fullConstants)
      info.constants = ReadConstantExtent(reinterpret_cast<const uint32_t*>(spirv.data()), spirv.size() / 4);
    {
      // Sorties du SPIR-V : OpDecorate (71) Location (30), OpVariable (59) de classe Output (3) ; bits des Location des sorties.
      const uint32_t* w = reinterpret_cast<const uint32_t*>(spirv.data());
      const size_t n = spirv.size() / 4;
      std::unordered_map<uint32_t, uint32_t> locations;
      std::vector<uint32_t> outputs;
      for (size_t i = 5; i < n;) {
        const uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!count) break;
        if (op == 71 && count >= 4 && w[i + 2] == 30) locations[w[i + 1]] = w[i + 3];
        if (op == 59 && count >= 4 && w[i + 3] == 3) outputs.push_back(w[i + 2]);
        i += count;
      }
      uint32_t mask = 0;
      for (uint32_t id : outputs)
        if (auto l = locations.find(id); l != locations.end() && l->second < 4) mask |= 1u << l->second;
      if (mask) info.color_outputs = mask;
    }
    if (const uint8_t* data = container_ ? container_(key) : nullptr) {
      const uint32_t shader = xenos::LoadBE32(data + 0x18);
      info.microcode_offset = xenos::LoadBE32(data + shader);
      info.interpolators = ngpu_core::ReadInterpolators(data);
      // DASH_NGPU_NOFORCEDFILTER=1 : filtres de la fetch constant seulement, pour comparer.
      if (static const bool constant_only = std::getenv("DASH_NGPU_NOFORCEDFILTER") != nullptr; !constant_only)
        info.filters = ngpu_core::ReadFetchFilters(data + xenos::LoadBE32(data + 4) + info.microcode_offset, xenos::LoadBE32(data + shader + 4));
      if (info.filters.conflict) ++stats_["shader sampling one texture with two filters (the fetch constant's)"];
      if (xenos::LoadBE32(data) & 1) {
        // VertexShader: field18 at +0x18 and the element count at +0x1C of
        // the Shader struct; elements after field18 dwords from +0x24.
        const uint32_t field18 = xenos::LoadBE32(data + shader + 0x18);
        const uint32_t count = xenos::LoadBE32(data + shader + 0x1C);
        // As XenosRecomp decides: a vfetch whose index is not the vertex's.
        const std::vector<bool> computed = ngpu_core::ComputedVertexIndices(
            data + xenos::LoadBE32(data + 4) + info.microcode_offset, xenos::LoadBE32(data + shader + 4));
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t value = xenos::LoadBE32(data + shader + 0x24 + 4 * (field18 + i));
          const uint32_t address = value & 0xFFF;
          // The original vfetch's destination register (from the container's
          // microcode): what the recompiled shader reads the element from.
          const uint32_t virtualSize = xenos::LoadBE32(data + 4);
          const uint8_t* instruction = data + virtualSize + info.microcode_offset + address * 12;
          const uint32_t word0 = xenos::LoadBE32(instruction);
          info.elements.push_back({address, (value >> 12) & 0xF, (value >> 16) & 0xF,
                                   (word0 >> 12) & 0x3F,
                                   xenos::LoadBE32(instruction + 4) & 0xFFF,
                                   ((word0 >> 5) & 0x3F) | (word0 >> 30) << 6,
                                   address < computed.size() && computed[address]});
        }
      }
    }
  }
  return info.valid ? &info : nullptr;
}

const plume::RenderShader* Renderer::LinkedPixelShader(const Shader& vs, uint64_t vs_key, const Shader& ps, uint64_t ps_key,
                                                       const xenos::DeviceState& state) {
  auto link = ngpu_core::LinkInterpolators(vs.interpolators, ps.interpolators);
  static const bool noFlat = [] { const char* e = std::getenv("DASH_NGPU_FLAT"); return e && *e == '0'; }();  // comparison: all smooth
  const uint16_t flat = noFlat ? 0 : ngpu_core::FlatInterpolators(state.Reg(0x2182), state.Reg(0x2180), ps.interpolators);
  if (flat) ++stats_["draws with flat pixel inputs"];
  if (!link && !flat) return ps.shader.get();
  if (!link) std::iota(link.emplace().begin(), link->end(), uint8_t(0));
  auto& shader = linked_shaders_[{ps_key, flat, *link}];
  if (!shader) {
    std::vector<uint8_t> spirv;
    if (!shader_provider_->Find(ps_key, spirv)) return ps.shader.get();
    ngpu_core::LinkInputLocations(spirv, *link, flat);
    shader = device_->createShader(spirv.data(), spirv.size(), "main", RenderShaderFormat::SPIRV);
    static const bool log = std::getenv("DASH_NGPU_LINKLOG") != nullptr;
    if (log) fprintf(stderr, "[link] vs %016llX ps %016llX : variante du shader de pixels, registres plats %04X (param_shade %04X)\n", (unsigned long long)vs_key,
                     (unsigned long long)ps_key, flat, state.Reg(0x2182) & 0xFFFF);
  }
  return shader.get();
}

uint32_t Renderer::ResolvedIndex(Texture& texture, uint32_t swizzle) {
  if (swizzle == 0x688) return texture.index;  // xyzw (0, 1, 2, 3)
  auto& [view, index] = texture.swizzled_views[swizzle];
  if (!view) {
    RenderTextureViewDesc desc;
    desc.format = texture.format;
    desc.dimension = RenderTextureViewDimension::TEXTURE_2D;
    desc.mipLevels = 1;
    desc.componentMapping = SwizzleMapping(swizzle);
    view = texture.texture->createTextureView(desc);
    WriteSlot(1, index, texture.texture.get(), view.get());
  }
  return index;
}

uint32_t Renderer::StreamSize(const DrawCall& call, uint32_t address, uint32_t size, uint32_t stride, uint32_t margin) {
  if (size < 64u << 10 || !stride) return size;
  StreamEnd& end = stream_ends_.try_emplace(address + size, StreamEnd{address}).first->second;
  end.shared |= end.address != address;
  if (!end.shared) return size;
  if (drawn_vertices_ < 0) {
    if (!call.indices_size) {
      drawn_vertices_ = int64_t(call.start) + call.count;
    } else {
      const uint32_t width = call.indices_32bit ? 4 : 2;
      const uint32_t first = std::min(call.start, call.indices_size / width);
      const uint32_t count = std::min(call.count, call.indices_size / width - first);
      const uint8_t* indices = (call.inline_indices ? call.inline_indices : physical_ + call.indices_address) + size_t(first) * width;
      uint32_t last = 0;
      if (width == 4) {
        for (uint32_t i = 0; i < count; ++i) last = std::max(last, xenos::LoadBE32(indices + size_t(i) * 4));
      } else {
        for (uint32_t i = 0; i < count; ++i) last = std::max(last, uint32_t(uint16_t(indices[2 * i] << 8 | indices[2 * i + 1])));
      }
      drawn_vertices_ = std::max<int64_t>(int64_t(last) + int32_t(call.base_vertex) + 1, 1);
    }
  }
  return uint32_t(std::min<uint64_t>(size, uint64_t(drawn_vertices_) * stride + margin));
}

Renderer::GuestRange Renderer::GetGuestBuffer(uint32_t address, uint32_t size, uint64_t layout, uint32_t endian, bool plain,
                                              const std::function<void(uint8_t*)>& convert, bool part, uint32_t host_size) {
  if (!host_size) host_size = size;
  const uint64_t key = XXH3_64bits_withSeed(&address, 4, layout ^ uint64_t(size) << 32);
  BufferLookup& lookup = buffer_lookup_[key & (buffer_lookup_.size() - 1)];
  if (!lookup.buffer || lookup.key != key) lookup = {key, &guest_buffers_[key]};
  GuestBuffer& cached = *lookup.buffer;
  const bool new_frame = cached.last_used != frame_number_;
  cached.last_used = frame_number_;
  const bool known = cached.buffer || cached.stream_frame;
  const bool dirty = known && watcher_ && watcher_->Dirty(address, size, cached.watch_stamp);
  if (known && !dirty) {
    if (cached.buffer) {
      static const bool verify = getenv("NATIVE_GPU_VERIFY_TEXTURES") != nullptr;  // debugging
      if (verify) {
        const uint64_t hash = XXH3_64bits(physical_ + address, size);
        if (hash != cached.content_hash) {
          fprintf(stderr, "STALE buffer %08X size %X stamp %u\n", address, size, cached.watch_stamp);
          cached.content_hash = hash;
        }
      }
      return {cached.buffer.get(), 0, 0};
    }
    if (cached.stream_frame == frame_number_) return {cached.stream, cached.stream_offset, cached.stream_address};
    if (new_frame) ++cached.steady_frames;
  }
  struct BufferTimer {
    Renderer* renderer;
    StatClock::time_point start = StatClock::now();
    ~BufferTimer() {
      const double ms = StatClock::MsSince(start);
      renderer->timings_.buffer_ms += ms;
      renderer->buffer_frame_ms_ += ms;
    }
  } buffer_timer{this};
  // Converted in cached memory: reading the mapped buffer back is uncached, and
  // that alone took 5 ms a frame on the Deck.
  const auto fill = [&](uint8_t* data) {
    if (plain) {
      xenos::CopySwapEndian(data, physical_ + address, size, endian);
      return;
    }
    convert_buffer_.assign(physical_ + address, physical_ + address + size);
    convert(convert_buffer_.data());
    std::memcpy(data, convert_buffer_.data(), host_size);
  };
  bool hashed = false;
  if (dirty) {
    cached.steady_frames = 0;
    // A write nearby or of the same data (pages are watched as a whole): keep it.
    // Watched again before the contents are read: a write in between would be lost.
    cached.watch_stamp = watcher_->Watch(address, size);
    if (cached.buffer) {
      const uint64_t hash = XXH3_64bits(physical_ + address, size);
      if (hash == cached.content_hash) return {cached.buffer.get(), 0, 0};
      cached.content_hash = hash;
      hashed = true;
      // Written to by the game: the frame may still use the old copy.
      retired_buffers_.push_back(std::move(cached.buffer));
      ++stats_["buffers re-uploaded"];
      ++cached.rewrites;
    }
  } else if (!known) {
    ++stats_["buffers"];
    cached.address = address;
    cached.size = host_size;
    cached.part = part;
    guest_buffer_bytes_ += host_size;
    if (watcher_) cached.watch_stamp = watcher_->Watch(address, size);
  }
  static const bool streaming = [] { const char* e = getenv("DASH_NGPU_STREAM"); return !e || e[0] != '0'; }();
  if (streaming && cached.rewrites >= kStreamRewrites && cached.steady_frames < kSteadyFrames) {
    // Rewritten again and again (dynamic vertices, bone palettes): a copy in the frame's upload memory is cheaper than a new buffer.
    const uint64_t at = Allocate(nullptr, std::max(host_size, 4u), 16);  // may move to another upload buffer
    fill(upload_memory_ + at);
    cached.stream = upload_;
    cached.stream_offset = at;
    cached.stream_address = upload_address_ + at;
    cached.stream_frame = frame_number_;
    ++stats_["buffers streamed"];
    return {cached.stream, cached.stream_offset, cached.stream_address};
  }
  NoteCreated('b', address, size, host_size);
  if (!hashed) cached.content_hash = XXH3_64bits(physical_ + address, size);
  cached.stream_frame = 0;
  cached.steady_frames = 0;
  cached.buffer = device_->createBuffer(
      RenderBufferDesc::UploadBuffer(std::max(host_size, 4u), RenderBufferFlag::CONSTANT | RenderBufferFlag::VERTEX | RenderBufferFlag::INDEX));
  fill(static_cast<uint8_t*>(cached.buffer->map()));
  cached.buffer->unmap();
  return {cached.buffer.get(), 0, 0};
}

void Renderer::TrimGuestCaches() {
  static const uint64_t budget = [] { const char* e = getenv("DASH_NGPU_CACHE_MB"); return uint64_t(e ? strtoul(e, nullptr, 10) : 1536) << 20; }();
  // Left alone while used this recently; far past the budget, only what the last frames drew stays.
  const bool urgent = guest_buffer_bytes_ + guest_texture_bytes_ > budget / 2 * 3;
  if (!urgent && frame_number_ % 60) return;
  const uint64_t part_frames = 300, frames = urgent ? 8 : 120;
  for (auto it = composites_.begin(); it != composites_.end();) {  // made again from the resolved images if fetched later
    if (it->second.last_used + part_frames >= frame_number_) {
      ++it;
    } else {
      RetireGuest(it->second);
      it = composites_.erase(it);
      ++texture_generation_;  // a memorized binding may still hold its slot
    }
  }
  const auto dropBuffer = [&](auto it) {
    if (it->second.buffer) retired_buffers_.push_back(std::move(it->second.buffer));
    guest_buffer_bytes_ -= it->second.size;  // counted once, buffer or stream
    std::fill(buffer_lookup_.begin(), buffer_lookup_.end(), BufferLookup{});
    return guest_buffers_.erase(it);
  };
  for (auto it = guest_buffers_.begin(); it != guest_buffers_.end();)
    it = it->second.part && it->second.last_used + part_frames < frame_number_ ? dropBuffer(it) : std::next(it);
  if (guest_buffer_bytes_ + guest_texture_bytes_ <= budget) return;
  // Oldest first, down to three quarters of the budget. Textures the GPU built from resolved images stay: their memory may not hold them.
  std::vector<std::tuple<uint64_t, bool, uint64_t>> order;  // last use, texture, key
  for (const auto& [key, buffer] : guest_buffers_) order.emplace_back(buffer.last_used, false, key);
  for (const auto& [key, texture] : guest_textures_)
    if (texture.texture && texture.gpu_serials.empty()) order.emplace_back(texture.last_used, true, key);
  std::sort(order.begin(), order.end());
  for (const auto& [last_used, texture, key] : order) {
    if (last_used + frames >= frame_number_ || guest_buffer_bytes_ + guest_texture_bytes_ <= budget / 4 * 3) break;
    if (texture) {
      const auto it = guest_textures_.find(key);
      guest_texture_bytes_ -= it->second.guest_bytes;
      RetireGuest(it->second);
      guest_textures_.erase(it);
      std::erase(integer_tables_, key);
      ++stats_["guest textures dropped (cache budget)"];
    } else {
      dropBuffer(guest_buffers_.find(key));
      ++stats_["guest buffers dropped (cache budget)"];
    }
  }
}

void Renderer::NoteCreated(char kind, uint32_t address, uint32_t size, uint64_t bytes) {
  static const bool log = getenv("DASH_NGPU_MEMLOG") != nullptr;
  if (!log) return;
  Created& created = created_[{kind, address, size}];
  ++created.count;
  created.bytes += bytes;
}

void Renderer::LogMemory() {
  static const bool log = getenv("DASH_NGPU_MEMLOG") != nullptr;
  if (!log || frame_number_ % 60) return;
  uint64_t retired = 0, slots = 0, bytes[2] = {}, count[2] = {};
  for (const Frame& frame : frames_) retired += frame.retired_buffers.size() + frame.retired_textures.size();
  for (const auto& free : free_slots_) slots += free.size();
  std::vector<std::pair<Created, std::tuple<char, uint32_t, uint32_t>>> order;
  for (const auto& [what, created] : created_) {
    const int kind = std::get<0>(what) == 't';
    bytes[kind] += created.bytes;
    count[kind] += created.count;
    order.emplace_back(created, what);
  }
  fprintf(stderr, "[memlog f%llu] caches : %zu tampons (%llu Mo), %zu textures (%llu Mo) ; retires en attente %llu ; crees en 60 images : %llu tampons (%llu Mo), "
                  "%llu textures (%llu Mo), %llu tampons de depassement\n",
          (unsigned long long)frame_number_, guest_buffers_.size(), (unsigned long long)(guest_buffer_bytes_ >> 20), guest_textures_.size(),
          (unsigned long long)(guest_texture_bytes_ >> 20), (unsigned long long)retired, (unsigned long long)count[0], (unsigned long long)(bytes[0] >> 20), (unsigned long long)count[1],
          (unsigned long long)(bytes[1] >> 20), (unsigned long long)std::exchange(overflow_buffers_, 0));
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first.bytes > b.first.bytes; });
  for (size_t i = 0; i < std::min<size_t>(order.size(), 6); ++i)
    fprintf(stderr, "[memlog]   %s %08X taille %X : %llu fois, %llu Ko\n", std::get<0>(order[i].second) == 't' ? "texture" : "tampon", std::get<1>(order[i].second),
            std::get<2>(order[i].second), (unsigned long long)order[i].first.count, (unsigned long long)(order[i].first.bytes >> 10));
  created_.clear();
}

uint64_t Renderer::GuestBufferAddress(uint32_t address, uint32_t size, uint32_t endian, bool part) {
  constexpr uint64_t kLayout = 0x7665727465786964ull;  // no input slot's layout
  const GuestRange range = GetGuestBuffer(address, size, kLayout ^ endian, endian, true, {}, part);
  return range.address ? range.address : range.buffer ? range.buffer->getDeviceAddress() + range.offset : 0;
}

uint32_t Renderer::GetSampler(const xenos::TextureFetch& t) {
  RenderSamplerDesc desc;
  auto address = [](uint32_t clamp) {
    switch (clamp) {
      case 0: return RenderTextureAddressMode::WRAP;
      case 1: return RenderTextureAddressMode::MIRROR;
      case 3: return RenderTextureAddressMode::MIRROR_ONCE;
      case 6: case 7: return RenderTextureAddressMode::BORDER;
      default: return RenderTextureAddressMode::CLAMP;
    }
  };
  desc.addressU = address(t.clamp[0]);
  desc.addressV = address(t.clamp[1]);
  desc.addressW = address(t.clamp[2]);
  desc.magFilter = t.mag_filter == 1 ? RenderFilter::LINEAR : RenderFilter::NEAREST;
  desc.minFilter = t.min_filter == 1 ? RenderFilter::LINEAR : RenderFilter::NEAREST;
  // Mip filter: 0 point, 1 linear, 2 base map only.
  desc.mipmapMode = t.mip_filter == 1 ? RenderMipmapMode::LINEAR : RenderMipmapMode::NEAREST;
  desc.maxLOD = t.mip_filter == 2 ? 0.0f : 16.0f;
  desc.mipLODBias = t.lod_bias;
  // 0 disabled, 1 to 5: 1:1 to 16:1.
  if (t.aniso_filter >= 2 && t.aniso_filter <= 5) {
    desc.anisotropyEnabled = true;
    desc.maxAnisotropy = 1u << (t.aniso_filter - 1);
  }
  // Couleur de bordure de la fetch constant (modes 6 et 7) : 1 = blanc (cartes d'ombres : hors de la carte = eclaire), sinon noir
  // transparent. Niveau le plus fin permis : les niveaux au-dessus ne sont pas encore charges (flux de textures).
  desc.borderColor = t.border_color == 1 ? RenderBorderColor::OPAQUE_WHITE : RenderBorderColor::TRANSPARENT_BLACK;
  const bool border = std::any_of(std::begin(t.clamp), std::end(t.clamp), [](uint32_t c) { return c >= 6; });
  if (const float white = BorderWhite(t); border && t.border_color == 1 && white != 1.0f) {
    if (device_->getCapabilities().customBorderColor) desc.customBorder = white;
    else {
      desc.borderColor = RenderBorderColor::OPAQUE_BLACK;  // 0 = mesure absente, moins faux que 1
      ++stats_["white border of a raw integer texture replaced by black (no VK_EXT_custom_border_color)"];
    }
  }
  desc.minLOD = t.mip_filter == 2 ? 0.0f : float(t.mip_min_level);
  const uint32_t fields[] = {uint32_t(desc.addressU), uint32_t(desc.addressV), uint32_t(desc.addressW),
                             uint32_t(desc.magFilter), uint32_t(desc.minFilter), uint32_t(desc.mipmapMode),
                             uint32_t(desc.maxLOD), uint32_t(t.aniso_filter), uint32_t(int32_t(t.lod_bias * 32.0f)),
                             uint32_t(desc.borderColor), uint32_t(desc.minLOD), std::bit_cast<uint32_t>(desc.customBorder)};
  auto [it, inserted] = sampler_indices_.try_emplace(XXH3_64bits(fields, sizeof(fields)), 0);
  if (inserted && samplers_.size() < kSamplerHeapSize) {
    it->second = uint32_t(samplers_.size());
    samplers_.push_back(device_->createSampler(desc));
    sampler_set_->setSampler(it->second, samplers_.back().get());
  }
  return it->second;
}

bool Renderer::IntegerTextureStamp(uint32_t address, uint32_t& stamp) const {
  bool found = false;
  for (const uint64_t key : integer_tables_) {
    const auto it = guest_textures_.find(key);
    if (it == guest_textures_.end() || !it->second.texture || it->second.last_used != frame_number_) continue;
    const Texture& table = it->second;
    if (address - table.table_base >= table.table_bytes && !(table.table_mips && address - table.table_mips < table.table_bytes)) continue;
    stamp = found ? std::min(stamp, table.watch_stamp) : table.watch_stamp;
    found = true;
  }
  return found;
}

uint64_t Renderer::TextureContentHash(const xenos::TextureFetch& t, uint32_t byte_size) const {
  const auto t0 = StatClock::now();
  // Grandes textures : empreinte par quarts en parallèle puis empreinte des quatre (comparée seulement à elle-même).
  const auto content = [&](const uint8_t* p) -> uint64_t {
    if (byte_size < 131072) return XXH3_64bits(p, byte_size);
    uint64_t parts[4];
    const uint32_t quarter = byte_size / 4;
    ngpu_core::ParallelRows(4, 1, [&](uint32_t i0, uint32_t i1) {
      for (uint32_t i = i0; i < i1; ++i) parts[i] = XXH3_64bits(p + size_t(i) * quarter, i == 3 ? byte_size - 3 * quarter : quarter);
    });
    return XXH3_64bits(parts, sizeof(parts));
  };
  uint64_t hash = content(physical_ + (t.address & 0x1FFFFFFF));
  if (t.mip_address) hash ^= content(physical_ + (t.mip_address & 0x1FFFFFFF));
  const_cast<Renderer*>(this)->tex_hash_ms += StatClock::MsSince(t0);
  return hash;
}

// Retire l'image d'une texture invitee (gardee jusqu'a la fin de la trame qui l'enregistre) et libere son emplacement.
void Renderer::RetireGuest(Texture& guest) {
  if (!guest.texture) return;
  // A guest texture drawn into (GuestMaskFromResolved) may have framebuffers.
  for (auto it = framebuffers_.begin(); it != framebuffers_.end();) {
    if (it->first.first == guest.texture.get()) {
      retired_framebuffers_.push_back(std::move(it->second));
      it = framebuffers_.erase(it);
    } else {
      ++it;
    }
  }
  if (current_targets_.first == guest.texture.get()) current_targets_ = {};
  guest.render_target = false;
  layouts_.erase(guest.texture.get());
  retired_textures_.push_back(std::move(guest.texture));
  retired_views_.push_back(std::move(guest.view));
  if (guest.index) retired_slots_.emplace_back(guest.dimension, guest.index);
  guest.index = 0;
}

// Diagnostic : DASH_NGPU_GPURES_OFF=pile,k8,masque,direct desactive des classes du chemin GPU (bissection d'une difference).
static bool GpuResOff(const char* name) {
  static const std::string off = [] { const char* e = getenv("DASH_NGPU_GPURES_OFF"); return std::string(e ? e : ""); }();
  return off.find(name) != std::string::npos;
}

bool Renderer::ResolvedLayers(const xenos::TextureFetch& t, std::vector<Texture*>& layers) {
  static const bool enabled = [] { const char* e = getenv("DASH_NGPU_GPURES"); return !(e && e[0] == '0'); }();
  static const bool log = getenv("DASH_NGPU_GPURES_LOG") != nullptr;  // diagnostic : motifs de refus d'un lecteur d'une copie en attente
  auto refuse = [&](const char* why, uint32_t detail = 0) {
    if (log && serve_query_) {
      static std::map<std::string, uint64_t> counts;
      static uint64_t total = 0;
      ++counts[std::string(why) + " " + std::to_string(detail)];
      if (++total % 4000 == 0)
        for (const auto& [k, n] : counts) fprintf(stderr, "[gpures] refus %s : %llu\n", k.c_str(), (unsigned long long)n);
    }
    return false;
  };
  if (!enabled || !t.stacked || GpuResOff("pile")) return false;
  if (t.dimension != 1 || t.format != 32 || !t.tiled) return refuse("forme", t.format);
  if (t.mip_address || t.mip_max_level || t.mip_min_level || t.exp_adjust) return refuse("mips ou exp_adjust");
  if ((t.address & 0xFFF) || !t.depth || !t.width || !t.height) return refuse("adresse ou taille");
  if (TextureFormat(t) != RenderFormat::R16G16B16A16_FLOAT) return refuse("format hote", uint32_t(TextureFormat(t)));
  if (TextureScaling(t).components) return refuse("conversion", TextureScaling(t).components);
  // Same layer stride as xenos::UntileTexture (32x32 tiles, 4 KB).
  const uint32_t pitch = std::max(t.pitch, t.width);
  const uint32_t slice = (((pitch + 31) & ~31u) * ((t.height + 31) & ~31u) * 8 + 4095) & ~4095u;
  // A layer without resolved image (written by a memory export, or by a copy already written back) comes from guest memory: nullptr.
  layers.clear();
  uint32_t resolved = 0;
  for (uint32_t z = 0; z < t.depth; ++z) {
    auto it = resolved_.find((t.address + z * slice) & 0xFFFFF000);
    if (it == resolved_.end()) {
      layers.push_back(nullptr);
      continue;
    }
    const Texture& r = it->second;
    if (!r.texture || r.format != RenderFormat::R16G16B16A16_FLOAT) return refuse("couche format", uint32_t(r.format));
    if (r.gpu_guest_format != (t.format | (t.endian & 3u) << 8)) return refuse("couche format invite", r.gpu_guest_format);
    if (r.cover_w < t.width || r.cover_h < t.height) return refuse("couche couverture", r.cover_w * 10000 + r.cover_h);
    layers.push_back(&it->second);
    ++resolved;
  }
  if (!resolved) return refuse("aucune couche resolue");
  return true;
}

bool Renderer::ServesFromResolved(const xenos::TextureFetch& t) {
  std::vector<Texture*> layers;
  serve_query_ = true;
  RenderFormat pass_format;
  uint32_t pass_mode;
  float pass_scale;
  auto direct = resolved_.find(t.address & 0xFFFFF000);
  const bool served = ResolvedLayers(t, layers) || ResolvedPass(t, pass_format, pass_mode, pass_scale) || ResolvedCrop(t) ||
                      (direct != resolved_.end() && direct->second.texture && direct->second.pm4_guest_format && DirectUsable(direct->second, t));
  serve_query_ = false;
  if (!served && getenv("DASH_NGPU_GPURES_LOG") && !t.stacked) {
    static std::map<std::string, uint64_t> counts;
    static uint64_t total = 0;
    ++counts["fmt " + std::to_string(t.format) + " " + std::to_string(t.width) + "x" + std::to_string(t.height) + (t.tiled ? " tiled" : " lineaire") +
             " mip " + std::to_string(t.mip_max_level)];
    if (++total % 4000 == 0)
      for (const auto& [k, n] : counts) fprintf(stderr, "[gpures] refus non empile %s : %llu\n", k.c_str(), (unsigned long long)n);
  }
  return served;
}

// The stacked texture a PM4 draw fetches, made on the GPU: a layer written by a PM4 copy is its resolved image (the memory a resolve
// writes is that image converted to the destination format, here the identity) cropped to the fetch size; the other layers (memory
// exports) come from guest memory. The write-back of the copies (Pm4FlushCopies) waits for a reader that needs the memory.
Renderer::Texture* Renderer::GuestFromResolved(const xenos::TextureFetch& t, Texture& guest, const std::vector<Texture*>& layers) {
  std::vector<uint64_t> serials;
  for (const Texture* layer : layers) serials.push_back(layer ? layer->serial : 0);
  const RenderFormat format = RenderFormat::R16G16B16A16_FLOAT;
  const uint32_t pitch = std::max(t.pitch, t.width);
  const uint32_t slice = (((pitch + 31) & ~31u) * ((t.height + 31) & ~31u) * 8 + 4095) & ~4095u;
  const bool same = guest.texture && guest.dimension == 2 && guest.format == format && guest.width == t.width && guest.height == t.height &&
                    guest.depth == t.depth && guest.levels == 1 && guest.gpu_serials.size() == t.depth && guest.gpu_stamps.size() == t.depth;
  // Layers from guest memory are sent again when the memory was written since (page watch) or they were resolved images before.
  std::vector<bool> upload(t.depth, false), copy(t.depth, false);
  bool any = !same;
  for (uint32_t z = 0; z < t.depth; ++z) {
    if (layers[z]) {
      copy[z] = !same || guest.gpu_serials[z] != serials[z];
    } else {
      upload[z] = !same || guest.gpu_serials[z] != 0 || !watcher_ || watcher_->Dirty((t.address + z * slice) & 0x1FFFFFFF, slice, guest.gpu_stamps[z]);
    }
    any |= copy[z] || upload[z];
  }
  if (!any) {
    ++stats_["PM4 stacked textures resident on the GPU (unchanged)"];
    return &guest;
  }
  if (!same) {
    guest.dimension = 2;
    RetireGuest(guest);
    guest.format = format;
    guest.width = t.width;
    guest.height = t.height;
    guest.depth = t.depth;
    guest.levels = 1;
    guest.texture = device_->createTexture(RenderTextureDesc::Texture3D(t.width, t.height, t.depth, 1, format));
    RenderTextureViewDesc view;
    view.format = format;
    view.dimension = RenderTextureViewDimension::TEXTURE_3D;
    view.mipLevels = 1;
    view.componentMapping = SwizzleMapping(t.swizzle);
    guest.view = guest.texture->createTextureView(view);
    WriteSlot(2, guest.index, guest.texture.get(), guest.view.get());
    guest.gpu_stamps.assign(t.depth, 0);
    ++texture_generation_;
  }
  Transition(guest.texture.get(), RenderTextureLayout::COPY_DEST);
  const RenderBox box(0, 0, int32_t(t.width), int32_t(t.height), 0, 1);
  const xenos::TextureBlock block = xenos::GetTextureBlock(t.format);
  for (uint32_t z = 0; z < t.depth; ++z) {
    if (copy[z]) {
      Texture& layer = *layers[z];
      Transition(layer.texture.get(), RenderTextureLayout::COPY_SOURCE);
      commands_->copyTextureRegion(RenderTextureCopyLocation::Subresource(guest.texture.get()),
                                   RenderTextureCopyLocation::Subresource(layer.texture.get()), 0, 0, z, &box);
      Transition(layer.texture.get(), RenderTextureLayout::SHADER_READ);
      ++stats_["PM4 stacked layers copied on the GPU"];
    } else if (upload[z]) {
      const uint64_t size = uint64_t(t.width) * t.height * block.bytes;
      if (untile_buffer_.size() < size) untile_buffer_.resize(size);
      xenos::UntileTexture(physical_, t, z, untile_buffer_.data());
      const uint64_t at = Allocate(nullptr, size, 512);
      std::memcpy(upload_memory_ + at, untile_buffer_.data(), size);
      commands_->copyTextureRegion(RenderTextureCopyLocation::Subresource(guest.texture.get()),
                                   RenderTextureCopyLocation::PlacedFootprint(upload_, format, t.width, t.height, 1, t.width, at), 0, 0, z);
      if (watcher_) guest.gpu_stamps[z] = watcher_->Watch((t.address + z * slice) & 0x1FFFFFFF, slice);
      ++stats_["PM4 stacked layers uploaded from memory"];
    }
  }
  Transition(guest.texture.get(), RenderTextureLayout::SHADER_READ);
  guest.gpu_serials = serials;
  ++stats_["PM4 stacked textures built on the GPU from resolves"];
  return &guest;
}

// Trials Fusion, chaine de luminance : 64x64 -> 16x16 -> 4x4 -> 1x1 -> adaptation, chaque image etroite resolue sur 32 texels (pas de la
// copie) mais relue a sa largeur utile. La memoire invitee n'a pas ces flottants : sans cette coupe la moyenne vaut 0 (exposition fausse).
// DASH_NGPU_NORESOLVECROP=1 : memoire invitee (A/B).
Renderer::Texture* Renderer::ResolvedCrop(const xenos::TextureFetch& t) {
  static const bool enabled = !getenv("DASH_NGPU_NORESOLVECROP");
  if (!enabled || (t.address & 0xFFF)) return nullptr;
  auto it = resolved_.find(t.address & 0xFFFFF000);
  if (it == resolved_.end()) return nullptr;
  Texture& r = it->second;
  if (!r.texture || !r.pm4_guest_format || !xenos::IsCornerOfResolved(t, r.width, r.height)) return nullptr;
  xenos::TextureFetch whole = t;  // memes criteres que la lecture directe, a la taille pres
  whole.width = r.width;
  whole.height = r.height;
  return DirectUsable(r, whole) ? &r : nullptr;
}

Renderer::Texture* Renderer::GuestFromResolvedCrop(const xenos::TextureFetch& t, Texture& guest, Texture& source) {
  const bool same = guest.texture && guest.dimension == 1 && guest.format == source.format && guest.width == t.width && guest.height == t.height &&
                    guest.levels == 1 && guest.gpu_serials.size() == 1;
  if (same && guest.gpu_serials[0] == source.serial) return &guest;
  if (!same) {
    guest.dimension = 1;
    RetireGuest(guest);
    guest.format = source.format;
    guest.width = t.width;
    guest.height = t.height;
    guest.depth = 1;
    guest.levels = 1;
    guest.texture = device_->createTexture(RenderTextureDesc::Texture2D(t.width, t.height, 1, source.format));
    RenderTextureViewDesc view;
    view.format = source.format;
    view.dimension = RenderTextureViewDimension::TEXTURE_2D;
    view.mipLevels = 1;
    view.componentMapping = SwizzleMapping(t.swizzle);
    guest.view = guest.texture->createTextureView(view);
    WriteSlot(1, guest.index, guest.texture.get(), guest.view.get());
    guest.gpu_stamps.clear();
    ++texture_generation_;
  }
  Transition(guest.texture.get(), RenderTextureLayout::COPY_DEST);
  Transition(source.texture.get(), RenderTextureLayout::COPY_SOURCE);
  const RenderBox box(0, 0, int32_t(t.width), int32_t(t.height), 0, 1);
  commands_->copyTextureRegion(RenderTextureCopyLocation::Subresource(guest.texture.get()), RenderTextureCopyLocation::Subresource(source.texture.get()), 0, 0, 0,
                               &box);
  Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
  Transition(guest.texture.get(), RenderTextureLayout::SHADER_READ);
  guest.gpu_serials.assign(1, source.serial);
  ++stats_["PM4 textures cut from a wider resolved image"];
  return &guest;
}

Renderer::Texture* Renderer::ResolvedStrip(const xenos::TextureFetch& t) {
  static const bool enabled = [] { const char* e = getenv("DASH_NGPU_GPURES"); return !(e && e[0] == '0'); }();
  if (!enabled || !t.stacked || t.dimension != 1 || t.format != xenos::kTex_8_8_8_8 || !t.tiled || (t.address & 0xFFF) || !t.depth || t.width != 32 ||
      t.height != 32 || t.mip_address || t.mip_max_level || t.mip_min_level || t.exp_adjust || t.is_signed || t.is_integer)
    return nullptr;
  auto it = resolved_.find(t.address & 0xFFFFF000);
  if (it == resolved_.end() || !it->second.texture) return nullptr;
  Texture& r = it->second;
  if (!r.pm4 || r.format != RenderFormat::R8G8B8A8_UNORM || r.pm4_guest_format != (xenos::kTex_8_8_8_8 | (t.endian & 3u) << 8) || r.height < t.height ||
      r.width < 32 * t.depth)
    return nullptr;
  return &r;
}

Renderer::Texture* Renderer::GuestFromResolvedStrip(const xenos::TextureFetch& t, Texture& guest, Texture& strip) {
  const RenderFormat format = RenderFormat::R8G8B8A8_UNORM;
  const bool same = guest.texture && guest.dimension == 2 && guest.format == format && guest.width == t.width && guest.height == t.height &&
                    guest.depth == t.depth && guest.levels == 1 && guest.gpu_serials.size() == 1;
  if (same && guest.gpu_serials[0] == strip.serial) return &guest;
  if (!same) {
    guest.dimension = 2;
    RetireGuest(guest);
    guest.format = format;
    guest.width = t.width;
    guest.height = t.height;
    guest.depth = t.depth;
    guest.levels = 1;
    guest.texture = device_->createTexture(RenderTextureDesc::Texture3D(t.width, t.height, t.depth, 1, format));
    RenderTextureViewDesc view;
    view.format = format;
    view.dimension = RenderTextureViewDimension::TEXTURE_3D;
    view.mipLevels = 1;
    view.componentMapping = SwizzleMapping(t.swizzle);
    guest.view = guest.texture->createTextureView(view);
    WriteSlot(2, guest.index, guest.texture.get(), guest.view.get());
    guest.gpu_stamps.clear();
    ++texture_generation_;
  }
  Transition(guest.texture.get(), RenderTextureLayout::COPY_DEST);
  Transition(strip.texture.get(), RenderTextureLayout::COPY_SOURCE);
  for (uint32_t z = 0; z < t.depth; ++z) {
    const RenderBox box(int32_t(32 * z), 0, int32_t(32 * z + t.width), int32_t(t.height), 0, 1);
    commands_->copyTextureRegion(RenderTextureCopyLocation::Subresource(guest.texture.get()), RenderTextureCopyLocation::Subresource(strip.texture.get()), 0, 0, z,
                                 &box);
  }
  Transition(strip.texture.get(), RenderTextureLayout::SHADER_READ);
  Transition(guest.texture.get(), RenderTextureLayout::SHADER_READ);
  guest.gpu_serials.assign(1, strip.serial);
  ++stats_["PM4 stacked textures cut from a resolved strip"];
  return &guest;
}

bool Renderer::DirectUsable(const Texture& r, const xenos::TextureFetch& t) {
  // k_16_EXPAND / k_16_16_EXPAND / k_16_16_16_16_EXPAND (27..29) se lisent comme les formats flottants 16 bits (30..32) : Trials Fusion copie son
  // HDR en k_16_16_16_16_FLOAT (RB_COPY_DEST_INFO 0000F001) puis le relit en k_16_16_16_16_EXPAND (bloom, luminance). Sans cette equivalence l'image
  // resolue etait refusee et le fetch lisait la memoire invitee (profondeur perimee de la meme adresse) : bloom sature = voile blanc (mesure 21/12).
  static const bool expandAsFloat = !getenv("DASH_NGPU_NOEXPANDFLOAT");
  const auto family = [](uint32_t f) { return expandAsFloat && f >= 27 && f <= 29 ? f + 3 : f; };
  return t.dimension == 1 && !t.stacked && family(t.format) == family(r.pm4_guest_format & 0xFF) && t.endian == (r.pm4_guest_format >> 8 & 3) && t.tiled &&
         !t.mip_address && !t.mip_max_level && !t.mip_min_level && t.width == r.width && t.height == r.height && !t.exp_adjust;
}

Renderer::Texture* Renderer::ResolvedPass(const xenos::TextureFetch& t, RenderFormat& format, uint32_t& mode, float& scale) {
  scale = 1.0f;
  static const bool enabled = [] { const char* e = getenv("DASH_NGPU_GPURES"); return !(e && e[0] == '0'); }();
  const bool packed1010102 = xenos::BaseTextureFormat(t.format) == xenos::kTex_2_10_10_10;
  if (!enabled || t.stacked || t.dimension != 1 ||
      (t.format != xenos::kTex_DXT3A_AS_1_1_1_1 && t.format != 2 && t.format != 25 && t.format != xenos::kTex_8_8_8_8 && t.format != xenos::kTex_5_6_5 &&
       !packed1010102) || !t.tiled || t.mip_address ||
      GpuResOff(t.format == 2 ? "k8" : t.format == 25 ? "k1616" : packed1010102 ? "k2101010" : "masque") || t.mip_max_level || t.mip_min_level ||
      (t.exp_adjust && t.format != 25 && !packed1010102) || (t.address & 0xFFF) || !t.width || !t.height)
    return nullptr;
  auto it = resolved_.find(t.address & 0xFFFFF000);
  if (it == resolved_.end()) return nullptr;
  Texture& r = it->second;
  if (t.format == 25 && t.is_signed && t.is_integer && r.texture)   // also an image already in floats (copy with an exponent bias)
    signed_k1616_.insert(t.address & 0xFFFFF000);   // le prochain resolve vers cette adresse garde le flottant (Resolve)
  if (!r.texture || (r.gpu_guest_format >> 8) != (t.endian & 3u) ||
      xenos::BaseTextureFormat(r.gpu_guest_format & 0xFF) != xenos::BaseTextureFormat(t.format)) {
    if (t.format == 25 && t.is_signed && t.is_integer) ++stats_["signed k_16_16 fetch skipped (resolved image not marked as covering the copy)"];
    return nullptr;
  }
  if (t.format == 25 && t.is_signed && t.is_integer) {
    // Trials Fusion, chaine de luminance (log de luminance, negative) : resolve k_16_16 entier signe avec biais +10 (RB_COPY_DEST_INFO
    // 000A6C81 : octets bruts = valeur * 2^10), relu par tfetch signe + entier + exp_adjust -15 (valeur = octets bruts * 2^-15). L'image
    // UNORM ecrasait les valeurs negatives a 0 (luminance moyenne 0 -> exposition maximale, image blanche) : un resolve vers cette
    // adresse garde alors les flottants de la cible (Resolve, signed_k1616_, fixed_bias) et le pass GPU applique 2^(biais + exp_adjust).
    const ScaledTexture sc = TextureScaling(t);
    // Quarter of a shadow image redrawn alone (Trials Fusion, 256x256 of 512x512): the rest of the texture is zero, as in the guest memory,
    // as long as no other copy went there. Read from the memory, the shadow was one frame late and its 1 MB sent again every frame.
    static const bool partly = getenv("DASH_NGPU_NOPARTLYRESOLVED") == nullptr;
    const auto alone = [&] {
      const uint32_t first = t.address & 0x1FFFF000, bytes = xenos::TextureByteSize(t);
      return std::none_of(resolved_.begin(), resolved_.end(), [&](const auto& other) {
        const uint32_t at = other.first & 0x1FFFF000;
        return at > first && at - first < bytes;
      });
    };
    const bool covered = r.cover_w >= t.width && r.cover_h >= t.height;
    if (sc.components != 2 || sc.bits != 16 ||
        (!covered && !(partly && xenos::IsPartlyResolved(t, r.cover_w, r.cover_h, r.partial_pitch, r.partial_height) && alone()))) {
      ++stats_["signed k_16_16 fetch skipped (" + std::to_string(t.width) + "x" + std::to_string(t.height) + " not covered by the resolved " +
               std::to_string(r.cover_w) + "x" + std::to_string(r.cover_h) + ")"];
      return nullptr;
    }
    if (r.format != RenderFormat::R16G16_FLOAT) {
      ++stats_["signed k_16_16 fetch skipped (UNORM image, float kept from the next resolve)"];
      return nullptr;
    }
    format = ScaledFormat(sc);
    mode = 0;
    scale = std::ldexp(1.0f, r.fixed_bias + t.exp_adjust);
    return &r;
  }
  if (t.format == 25) {  // k_16_16 read as floats (exp_adjust: value * 2^exp): the UNORM image already holds raw / 65535
    const ScaledTexture sc = TextureScaling(t);
    if (r.format != RenderFormat::R16G16_UNORM || sc.components != 2 || t.is_integer || t.is_signed || r.cover_w < t.width || r.cover_h < t.height)
      return nullptr;
    format = ScaledFormat(sc);
    mode = 0;
    scale = std::ldexp(1.0f, t.exp_adjust);
    return &r;
  }
  if (packed1010102) {
    // G-buffer de Trials Fusion (normales) : copie k_2_10_10_10 jamais ecrite en memoire invitee. Flottants 32 bits : le shader
    // compare l'alpha (2 bits, identifiant de matiere) par egalite. Signes et exp_adjust appliques par la passe (mode 11).
    if (r.format != RenderFormat::R16G16B16A16_FLOAT || t.is_integer || r.cover_w < t.width || r.cover_h < t.height) return nullptr;
    format = RenderFormat::R32G32B32A32_FLOAT;
    mode = 11;
    scale = std::ldexp(1.0f, t.exp_adjust);
    return &r;
  }
  if (r.format != RenderFormat::R8G8B8A8_UNORM) return nullptr;
  if (t.format == xenos::kTex_8_8_8_8) {
    // PM4 copy narrower than the destination pitch, fetched at its real size (Trials HD luminance 16x16, 4x4, 1x1 in 32 texels): the
    // image in memory order, cut. Read from the guest memory it was never written: average luminance 0, white scene.
    if (!r.pm4_guest_format || t.exp_adjust || r.cover_w < t.width || r.cover_h < t.height || (r.width == t.width && r.height == t.height))
      return nullptr;
    format = RenderFormat::R8G8B8A8_UNORM;
    mode = 0;
    return &r;
  }
  if (t.format == xenos::kTex_5_6_5) {  // the image in memory order (x = low bits), as ExpandPacked gives it; 8 bits per component
    if (r.cover_w < t.width || r.cover_h < t.height) return nullptr;
    format = RenderFormat::R8G8B8A8_UNORM;
    mode = 0;
    return &r;
  }
  if (t.format == 2 && (r.cover_w < t.width || r.cover_h < t.height)) return nullptr;
  if (t.format == 2) {
    if (TextureFormat(t) != RenderFormat::R8_UNORM || TextureScaling(t).components) return nullptr;
    format = RenderFormat::R8_UNORM;
    mode = 0;
  } else {
    format = RenderFormat::R8G8B8A8_UNORM;
    mode = 4;
  }
  return &r;
}

// The texture a PM4 draw fetches, made on the GPU from the resolved image it reads: converted as the memory copy
// (Pm4FlushCopies) would be decoded (mode 4: dashnui mask, thresholded and swizzled as xenos::ExpandDXT3AAs1111 with the low-red
// order; mode 0: k_8, the first component), cropped to the fetch size.
Renderer::Texture* Renderer::GuestPassFromResolved(const xenos::TextureFetch& t, Texture& guest, Texture& source, RenderFormat format, uint32_t mode, float scale) {
  const bool same = guest.texture && guest.render_target && guest.dimension == 1 && guest.format == format && guest.width == t.width &&
                    guest.height == t.height && guest.depth == 1 && guest.levels == 1;
  guest.signs_applied = mode == 11;
  if (same && guest.gpu_serials.size() == 1 && guest.gpu_serials[0] == source.serial) {
    ++stats_["PM4 converted textures resident on the GPU (unchanged)"];
    return &guest;
  }
  if (!same) {
    guest.dimension = 1;
    RetireGuest(guest);
    guest.format = format;
    guest.width = t.width;
    guest.height = t.height;
    guest.depth = 1;
    guest.levels = 1;
    guest.texture = device_->createTexture(RenderTextureDesc::ColorTarget(t.width, t.height, format));
    guest.render_target = true;
    RenderTextureViewDesc view;
    view.format = format;
    view.dimension = RenderTextureViewDimension::TEXTURE_2D;
    view.mipLevels = 1;
    view.componentMapping = SwizzleMapping(t.swizzle);
    guest.view = guest.texture->createTextureView(view);
    WriteSlot(1, guest.index, guest.texture.get(), guest.view.get());
    ++texture_generation_;
  }
  Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
  SetTargets(guest.texture.get(), nullptr);
  const uint64_t key = uint64_t(format) | 1ull << 62;
  auto& pipeline = pipelines_[key];
  if (!pipeline) {
    RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = resolve_layout_.get();
    desc.vertexShader = resolve_vs_.get();
    desc.pixelShader = resolve_ps_.get();
    desc.renderTargetFormat[0] = format;
    desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
    desc.renderTargetCount = 1;
    pipeline = device_->createGraphicsPipeline(desc);
  }
  ResolvePushConstants push{source.index, mode, scale, mode == 4 ? int32_t(source.cover_w) : 0, mode == 4 ? int32_t(source.cover_h) : 0,
                            mode == 11 ? t.signs : 0u};
  commands_->setGraphicsPipelineLayout(resolve_layout_.get());
  commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
  main_layout_bound_ = false;
  commands_->setPipeline(pipeline.get());
  commands_->setGraphicsPushConstants(0, &push);
  RenderViewport viewport(0.0f, 0.0f, float(t.width), float(t.height));
  RenderRect scissor(0, 0, int32_t(t.width), int32_t(t.height));
  if (source.width < t.width || source.height < t.height) {  // IsPartlyResolved: nothing to read past the source
    commands_->clearColor(0, RenderColor(0.0f, 0.0f, 0.0f, 0.0f), &scissor, 1);
    scissor = RenderRect(0, 0, int32_t(std::min(source.width, t.width)), int32_t(std::min(source.height, t.height)));
    ++stats_["PM4 converted textures built from a partial copy"];
  }
  commands_->setViewports(&viewport, 1);
  commands_->setScissors(&scissor, 1);
  commands_->drawInstanced(3, 1, 0, 0);
  Transition(guest.texture.get(), RenderTextureLayout::SHADER_READ);
  guest.gpu_serials.assign(1, source.serial);
  ++stats_["PM4 converted textures built on the GPU from resolves"];
  return &guest;
}

Renderer::Texture* Renderer::GetGuestTexture(const xenos::TextureFetch& fetch, bool exact_contents) {
  struct Timer {
    Renderer& r;
    StatClock::time_point t0 = StatClock::now();
    ~Timer() { r.guest_texture_ms += StatClock::MsSince(t0); }
  } timer{*this};
  // 1D plus large qu'une image hote (16384) : repliee en k rangees contigues de W/k texels (W/k multiple de 32 = pas lineaire
  // exact), lue par tfetch1D de XenosRecomp (indice de texel = u * largeur * hauteur). Trame de profondeur brute de dashnui :
  // 19200 texels 16_16_16_16 -> 9600 x 2.
  xenos::TextureFetch t = fetch;
  if (t.dimension == 0 && t.width > 16384) {
    for (uint32_t k = 2; k <= 64; ++k) {
      if (t.width % k || (t.width / k) % 32 || t.width / k > 16384) continue;
      t.dimension = 1;
      t.width /= k;
      t.height = k;
      t.pitch = t.width;
      t.tiled = false;
      break;
    }
  }
  const uint32_t fields[] = {t.format, t.endian, t.tiled, t.pitch, t.address, t.mip_address, t.dimension,
                             t.width, t.height, t.depth, t.swizzle, t.is_signed, t.is_integer, uint32_t(t.exp_adjust),
                             xenos::BaseTextureFormat(t.format) == xenos::kTex_2_10_10_10 || xenos::BaseTextureFormat(t.format) == xenos::kTex_10_11_11 ||
                             xenos::BaseTextureFormat(t.format) == xenos::kTex_11_11_10
                         ? t.signs
                         : xenos::OffsetSignedBytes(t)};
  const uint64_t key = XXH3_64bits(fields, sizeof(fields));
  auto [it, inserted] = guest_textures_.try_emplace(key);
  Texture* entry = &it->second;  // l'image faite des images resolues, ou celle de la memoire si jamais resolue
  entry->last_used = frame_number_;
  entry->linear_stored = false;  // sauf copie d'images resolues ci-dessous, lineaires comme elles
  entry->signs_applied = false;  // sauf la passe mode 11 (GuestPassFromResolved)
  // in_composite : la resolution suivante de la source perime les liaisons memorisees, donc la copie est refaite.
  const auto from = [](Texture* made, Texture& source) {
    made->linear_stored = source.linear_stored;
    source.in_composite = true;
    return made;
  };
  if (t.stacked) {
    std::vector<Texture*> layers;
    if (ResolvedLayers(t, layers)) {
      for (Texture* layer : layers) layer->in_composite = true;
      return from(GuestFromResolved(t, *entry, layers), *layers.front());
    }
    if (Texture* strip = ResolvedStrip(t)) return from(GuestFromResolvedStrip(t, *entry, *strip), *strip);
  } else {
    RenderFormat pass_format;
    uint32_t pass_mode;
    float pass_scale;
    if (Texture* source = ResolvedPass(t, pass_format, pass_mode, pass_scale)) {
      source->in_composite = true;
      return GuestPassFromResolved(t, *entry, *source, pass_format, pass_mode, pass_scale);
    }
    if (Texture* source = ResolvedCrop(t)) return from(GuestFromResolvedCrop(t, *entry, *source), *source);
  }
  // Built on the GPU from resolved images until now: the memory decides again, in an image of its own. Sharing one image sent the
  // same bytes again each time the fetch went from one to the other (Trials Evolution: a depth resolve over its colour image,
  // 1024x608 untiled and expanded every frame); its own page watch says when those bytes change.
  if (!entry->gpu_serials.empty()) std::tie(it, inserted) = guest_textures_.try_emplace(key ^ 0x6D656D6F72790001ull);
  Texture& guest = it->second;
  guest.last_used = frame_number_;
  guest.linear_stored = false;
  guest.signs_applied = false;
  const uint32_t byteSize = xenos::TextureByteSize(t);
  if (!export_live_.empty() && (ExportOverlaps(t.address, byteSize) || (t.mip_address && ExportOverlaps(t.mip_address, byteSize)))) {
    export_retry_ = true;   // Draw s'arrete avant de dessiner
    return nullptr;
  }
  static const bool verifyTextures = getenv("NATIVE_GPU_VERIFY_TEXTURES") != nullptr;  // debugging
  // Frontal PM4 (dashnui) : textures ecrites par le GPU lui-meme (export, copies). Ces ecritures sont signalees au surveillant
  // (NotifyHostWrite de front_profile.cpp, tous les fronts) : le surveillant suffit, sans report. Ancien chemin
  // (DASH_NGPU_PM4HASH=1) : empreinte du contenu entier a chaque dessin (640x240 RGBA16F = 1,2 Mo par texture et par dessin).
  static const bool pm4_hash = [] { const char* e = getenv("DASH_NGPU_PM4HASH"); return e && e[0] == '1'; }();
  const bool exact = unscaled_ && pm4_hash;
  const bool no_defer = unscaled_ || exact_contents;
  if (static const uint32_t traceAddress = [] { const char* e = getenv("DASH_NGPU_TEXTRACE"); return e ? uint32_t(strtoul(e, nullptr, 16)) : 0u; }();
      traceAddress && (t.address & 0x1FFFFFFF) == traceAddress) {  // diagnostic : chemin pris pour cette texture a chaque recherche
    static int lines = 0;
    if (lines++ < 400)
      fprintf(stderr, "[textrace f%llu] %08X inserted %d texture %d dirty %d stamp %u\n", (unsigned long long)frame_number_, t.address, int(inserted),
              int(bool(guest.texture)), int(watcher_ && watcher_->Dirty(t.address & 0x1FFFFFFF, byteSize, guest.watch_stamp)), guest.watch_stamp);
  }
  if (!inserted && !verifyTextures && !exact && guest.texture &&
      !(watcher_ && (watcher_->Dirty(t.address & 0x1FFFFFFF, byteSize, guest.watch_stamp) ||
                     (t.mip_address && watcher_->Dirty(t.mip_address & 0x1FFFFFFF, byteSize, guest.watch_stamp))))) {
    return &guest;
  }
  struct UploadTimer {
    Renderer* renderer;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    double elapsed() const {
      return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    ~UploadTimer() {
      const double ms = elapsed();
      renderer->timings_.texture_ms += ms;
      renderer->texture_frame_ms_ += ms;
    }
  } upload_timer{this};
  std::optional<uint64_t> known_hash;  // empreinte du contenu deja calculee ci-dessous
  bool in_place = false;               // frontal PM4 : nouveau contenu envoye dans l'image existante
  if (!inserted) {
    if (verifyTextures && guest.texture) {
      const uint64_t hash = TextureContentHash(t, byteSize);
      if (hash != guest.content_hash &&
          !(watcher_ && watcher_->Dirty(t.address & 0x1FFFFFFF, byteSize, guest.watch_stamp))) {
        fprintf(stderr, "STALE %08X %ux%u fmt %u size %X stamp %u\n", t.address, t.width, t.height, t.format,
                byteSize, guest.watch_stamp);
        guest.content_hash = hash;
      }
    }
    if (!guest.texture ||
        !(exact || (watcher_ && (watcher_->Dirty(t.address & 0x1FFFFFFF, byteSize, guest.watch_stamp) ||
                       (t.mip_address && watcher_->Dirty(t.mip_address & 0x1FFFFFFF, byteSize, guest.watch_stamp)))))) {
      return guest.texture ? &guest : nullptr;
    }
    // Streaming rewrites many textures at once: past the frame's budget, keep
    // the old one for now rather than stall the frame. It stays dirty.
    // Except a texture the game rewrites frame after frame (the planes of a
    // video it decodes, Y/U/V/A in the same memory each time): deferred, its
    // planes would come from different frames (Kinect Adventures!: wrong
    // colors and alpha, background video never shown).
    constexpr double kUpdateBudgetMs = 5.0;
    constexpr uint64_t kRewrittenWithinFrames = 8;  // a 30 fps video, two sets of planes, at 60 frames/s: 4
    const bool rewritten_often = guest.upload_frame + kRewrittenWithinFrames >= frame_number_;
    if (guest.texture && !no_defer && !rewritten_often && texture_frame_ms_ + upload_timer.elapsed() > kUpdateBudgetMs) {
      ++timings_.textures_deferred;
      if (static const bool textureLog = getenv("DASH_NGPU_TEXLOG") != nullptr; textureLog)  // debugging
        fprintf(stderr, "[tex deferred f%llu] %08X %ux%u last upload f%llu\n", (unsigned long long)frame_number_, t.address, t.width,
                t.height, (unsigned long long)guest.upload_frame);
      return &guest;
    }
    // A write nearby or of the same data (pages are watched as a whole): keep it.
    // Watched again BEFORE the hash: a write between the hash and the watch would be lost (font atlas, letters missing for good).
    if (guest.texture) {
      uint32_t stamp = guest.watch_stamp;
      if (watcher_) {
        stamp = watcher_->Watch(t.address & 0x1FFFFFFF, byteSize);
        if (t.mip_address) watcher_->Watch(t.mip_address & 0x1FFFFFFF, byteSize);
      }
      const uint64_t hash = TextureContentHash(t, byteSize);
      known_hash = hash;
      if (hash == guest.content_hash) {
        guest.watch_stamp = stamp;
        ++timings_.textures_unchanged;
        if (exact) ++stats_["PM4 textures compared: unchanged"];
        return &guest;
      }
    }
    // Frontal PM4 (dashnui, DASH_NGPU_PM4INPLACE=0 : nouvelle image) : textures reecrites par ses copies a chaque tampon ; le
    // contenu est envoye dans l'image existante si sa forme ne change pas (sans creation d'image, de vue ni de descripteur). La
    // barriere SHADER_READ -> COPY_DEST ordonne la copie apres les dessins deja enregistres ou soumis qui la lisent.
    static const bool pm4_in_place = [] { const char* e = getenv("DASH_NGPU_PM4INPLACE"); return !(e && e[0] == '0'); }();
    in_place = unscaled_ && pm4_in_place && guest.texture;
  }
  if (!inserted && !in_place) {
    // Written to by the game: upload again into a new texture, same slot.
    layouts_.erase(guest.texture.get());
    retired_textures_.push_back(std::move(guest.texture));
    retired_views_.push_back(std::move(guest.view));
    if (guest.index) retired_slots_.emplace_back(guest.dimension, guest.index);
    guest.index = 0;
    ++stats_["textures re-uploaded"];
    if (exact) ++stats_["PM4 textures compared: re-uploaded"];
  }
  ++timings_.textures;
  ++texture_generation_;
  ++tex_uploads;
  tex_upload_bytes += byteSize;
  struct UntileTimer {
    Renderer& r;
    StatClock::time_point t0 = StatClock::now();
    ~UntileTimer() { r.tex_untile_ms += StatClock::MsSince(t0); }
  } untile_timer{*this};
  // The mip chain lives elsewhere and fits in the size of level 0.
  if (watcher_) {
    const auto watch_start = std::chrono::steady_clock::now();
    guest.watch_stamp = watcher_->Watch(t.address & 0x1FFFFFFF, byteSize);
    if (t.mip_address) watcher_->Watch(t.mip_address & 0x1FFFFFFF, byteSize);
    timings_.texture_watch_ms +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - watch_start).count();
  }
  NoteCreated('t', t.address, byteSize, byteSize);
  guest_texture_bytes_ -= guest.guest_bytes;
  guest.guest_bytes = uint64_t(byteSize) + (t.mip_address ? byteSize / 3 : 0);
  guest_texture_bytes_ += guest.guest_bytes;
  guest.content_hash = known_hash ? *known_hash : TextureContentHash(t, byteSize);
  guest.upload_frame = inserted ? 0 : frame_number_;  // seules les réécritures comptent (budget ci-dessus)
  // Une texture 1D est une 2D d'une rangée : XenosRecomp l'échantillonne comme une 2D (emplacements 2D).
  const uint32_t previous_dimension = guest.dimension;
  guest.dimension = t.stacked ? 2 : t.dimension == 0 ? 1 : t.dimension;
  if (in_place && previous_dimension != guest.dimension) {  // autre type d'image : une nouvelle (ancienne retiree)
    guest.dimension = previous_dimension;
    RetireGuest(guest);
    guest.dimension = t.stacked ? 2 : t.dimension == 0 ? 1 : t.dimension;
    in_place = false;
  }
  const ScaledTexture scaled = TextureScaling(t);
  const RenderFormat format = scaled.components ? ScaledFormat(scaled) : TextureFormat(t);
  if (scaled.components && inserted) ++stats_["textures read as integers or scaled (num_format, exp_adjust)"];
  if (inserted && t.format == xenos::kTex_1_5_5_5 && scaled.components) {
    guest.table_base = t.address & 0x1FFFFFFF;
    guest.table_mips = t.mip_address & 0x1FFFFFFF;
    guest.table_bytes = byteSize;
    integer_tables_.push_back(it->first);
  }
  if (t.dimension == 0 && t.width > 16384) {  // 1D plus large qu'une image 2D hote et sans repli exact (voir plus haut)
    ++stats_["texture skipped: 1D wider than 16384, format " + std::to_string(t.format)];
    return nullptr;
  }
  // Volume (LUT d'etalonnage), ou 2D empilee chargee couche par couche (pavage 2D, couches alignees sur 4 Ko) dans une texture 3D
  // hote : le shader la lit par tfetch3D ; niveau 0 seul, coordonnee z = couche (k / profondeur, ou k en texels).
  const bool volume = t.dimension == 2 || t.stacked;
  std::vector<xenos::MipLevel> levels = xenos::GetMipLevels(t);
  if (volume && levels.size() > 1) levels.resize(1);
  if (format == RenderFormat::UNKNOWN || levels.empty()) {
    ++stats_["texture skipped: dimension " + std::to_string(t.dimension) + " format " +
             std::to_string(t.format)];
    return nullptr;
  }
  const bool cube = !volume && t.dimension == 3;
  const uint32_t depth = volume ? t.depth : 1;
  const xenos::TextureBlock block = xenos::GetTextureBlock(t.format);
  // Volume : toutes les tranches depavees d'abord (rangees de blocs, tranche apres tranche).
  std::vector<uint8_t> slices;
  if (volume) {
    const uint64_t slice_size = uint64_t((t.width + block.size - 1) / block.size) * ((t.height + block.height() - 1) / block.height()) * block.bytes;
    slices.resize(slice_size * depth);
    if (t.stacked) {
      for (uint32_t z = 0; z < depth; ++z) xenos::UntileTexture(physical_, t, z, slices.data() + z * slice_size);
    } else if (!xenos::UntileTexture3D(physical_, t, slices.data())) {
      ++stats_["texture skipped: 3D, format " + std::to_string(t.format)];
      return nullptr;
    }
  }
  static const bool textureLog = getenv("DASH_NGPU_TEXLOG") != nullptr;  // debugging
  if (textureLog)
    fprintf(stderr, "[tex f%llu] %08X %ux%u fmt %u endian %u %s pitch %u mips %zu mip_address %08X swizzle %03X\n", (unsigned long long)frame_number_, t.address, t.width,
            t.height, t.format, t.endian, t.tiled ? "tiled" : "linear", t.pitch, levels.size(), t.mip_address, t.swizzle);
  if (static const char* dump = getenv("DASH_NGPU_TEXDUMP"); dump && textureLog) {  // raw guest bytes of the textures of a size "WxH" into $DASH_NGPU_TEXDUMP_DIR
    uint32_t w = 0, h = 0;
    static int written = 0;
    static const auto dumpStart = std::chrono::steady_clock::now();
    static const char* after = getenv("DASH_NGPU_TEXDUMP_AFTER");  // seconds since the first texture before dumping starts
    if (sscanf(dump, "%ux%u", &w, &h) == 2 && t.width == w && t.height == h && written < (getenv("DASH_NGPU_TEXDUMP_MAX") ? atoi(getenv("DASH_NGPU_TEXDUMP_MAX")) : 60) &&
        (!after || std::chrono::duration<double>(std::chrono::steady_clock::now() - dumpStart).count() >= atof(after))) {
      const char* dir = getenv("DASH_NGPU_TEXDUMP_DIR");
      char name[512];
      snprintf(name, sizeof name, "%s/%03d_%08X_%ux%u_f%u_e%u_%s_p%u.bin", dir ? dir : "/tmp", written++, t.address, t.width, t.height,
               t.format, t.endian, t.tiled ? "tiled" : "linear", t.pitch);
      if (FILE* f = fopen(name, "wb")) {
        fwrite(physical_ + (t.address & 0x1FFFFFFF), 1, byteSize, f);
        fclose(f);
      }
    }
  }
  const uint32_t dimension = volume ? 2u : cube ? 3u : 1u;
  const bool reuse = in_place && guest.dimension == dimension && guest.format == format && guest.width == t.width &&
                     guest.height == t.height && guest.levels == levels.size() && guest.depth == depth;
  if (in_place && !reuse) RetireGuest(guest);
  guest.format = format;
  guest.width = t.width;
  guest.height = t.height;
  guest.depth = depth;
  guest.levels = uint32_t(levels.size());
  const auto create_start = std::chrono::steady_clock::now();
  if (!reuse)
    guest.texture = device_->createTexture(
        volume ? RenderTextureDesc::Texture3D(t.width, t.height, depth, 1, format)
               : RenderTextureDesc::Texture(RenderTextureDimension::TEXTURE_2D, t.width, t.height, 1, uint32_t(levels.size()), cube ? 6 : 1,
                                            format, cube ? RenderTextureFlag::CUBE : RenderTextureFlag::NONE));
  timings_.texture_create_ms +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - create_start).count();
  Transition(guest.texture.get(), RenderTextureLayout::COPY_DEST);
  guest.offset_bytes = xenos::OffsetSignedBytes(t);
  const bool expand1111 = t.format == xenos::kTex_DXT3A_AS_1_1_1_1;  // blocs de 8 octets -> texels RGBA8
  for (uint32_t level = 0; level < levels.size(); ++level) {
    const xenos::MipLevel& m = levels[level];
    const uint32_t blocksX = (m.width + block.size - 1) / block.size;
    const uint32_t blocksY = (m.height + block.height() - 1) / block.height();
    for (uint32_t slice = 0; slice < (volume ? depth : cube ? 6u : 1u); ++slice) {
      // In cached memory: the upload buffer is slow to write out of order and to
      // read back (the byte swap), which froze the game at each new zone.
      const uint64_t levelSize = uint64_t(blocksX) * blocksY * block.bytes;
      if (untile_buffer_.size() < levelSize) untile_buffer_.resize(levelSize);
      if (volume)
        std::memcpy(untile_buffer_.data(), slices.data() + slice * levelSize, levelSize);
      else
        xenos::UntileLevel(physical_, t, m, slice, untile_buffer_.data());
      uint64_t at;
      if (t.format == xenos::kTex_1_5_5_5 && scaled.components) {
        // Lecture en entiers (num_format 1) : R, G, B = champs de 5 bits tels quels (0..31), A = 0 ou 1, en flottants 32 bits, fois 2^exp_adjust.
        const size_t texels = size_t(blocksX) * blocksY;
        at = Allocate(nullptr, texels * 8, 512);
        xenos::Expand1555Integer(untile_buffer_.data(), texels, std::ldexp(1.0f, t.exp_adjust), reinterpret_cast<uint16_t*>(upload_memory_ + at));
        if (static const uint32_t statAddress = [] { const char* e = getenv("DASH_NGPU_TEXSTAT"); return e ? uint32_t(strtoul(e, nullptr, 16)) : 0u; }();
            statAddress && (t.address & 0x1FFFFFFF) == statAddress) {  // diagnostic : contenu de la table de pages (niveau 0 : comptes ; DASH_NGPU_TEXSTAT_DIR : tous les niveaux)
          const uint8_t* raw = untile_buffer_.data();   // mots de 16 bits (ordre hote) : A R5 G5 B5
          uint64_t nonzero = 0, valid = 0, byLevel[32] = {};
          uint32_t maxXY = 0;
          for (size_t k = 0; k < texels; ++k) {
            const uint32_t v = uint32_t(raw[2 * k]) | uint32_t(raw[2 * k + 1]) << 8;
            const uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31, a = v >> 15;
            nonzero += (r | g | b | a) != 0;
            valid += a != 0;
            ++byLevel[r & 31];
            maxXY = std::max({maxXY, g, b});
          }
          if (const char* dir = getenv("DASH_NGPU_TEXSTAT_DIR"); dir && nonzero) {   // diagnostic : table en binaire (u16 hote A R5 G5 B5 par entree), un fichier par niveau, ecrase a chaque envoi
            char path[512];
            snprintf(path, sizeof(path), "%s/table_l%u_%ux%u.bin", dir, level, m.width, m.height);
            if (FILE* f = fopen(path, "wb")) { fwrite(raw, 2, texels, f); fclose(f); }
          }
          if (level == 0)
            fprintf(stderr, "[texstat] table de pages %08X %ux%u : %llu/%zu entrees non nulles, %llu avec A=1, max(G,B) %u ; R : ", t.address, m.width, m.height,
                  (unsigned long long)nonzero, texels, (unsigned long long)valid, maxXY);
          if (level == 0) {
            for (uint32_t k = 0; k < 32; ++k) if (byLevel[k]) fprintf(stderr, "%u:%llu ", k, (unsigned long long)byLevel[k]);
          fputc('\n', stderr);
          }
        }
      } else if (t.format == xenos::kTex_1_5_5_5) {
        const uint64_t size = uint64_t(blocksX) * blocksY * 4;
        uint8_t* texels = ExpandBuffer(size);
        xenos::Expand1555(untile_buffer_.data(), size_t(blocksX) * blocksY, texels);
        at = Allocate(nullptr, size, 512);
        std::memcpy(upload_memory_ + at, texels, size);
      } else if (t.format == xenos::kTex_DXT5A) {
        const uint64_t size = uint64_t(blocksX) * 4 * blocksY * 4;
        uint8_t* texels = ExpandBuffer(size);
        xenos::ExpandDXT5A(untile_buffer_.data(), blocksX, blocksY, texels);
        at = Allocate(nullptr, size, 512);
        std::memcpy(upload_memory_ + at, texels, size);
      } else if (expand1111) {
        const uint64_t size = uint64_t(blocksX) * 4 * blocksY * 4 * 4;
        uint8_t* texels = ExpandBuffer(size);
        xenos::ExpandDXT3AAs1111(untile_buffer_.data(), blocksX, blocksY, texels, low_red_masks_.count(t.address & 0x1FFFF000) != 0);
        if (static const uint32_t statMask = [] { const char* e = getenv("DASH_NGPU_TEXSTAT"); return e ? uint32_t(strtoul(e, nullptr, 16)) : 0u; }();
            statMask && level == 0 && (t.address & 0x1FFFFFFF) == statMask) {  // diagnostic : texels non nuls du masque envoye au GPU
          static int lines = 0;
          uint32_t x0 = ~0u, x1 = 0, y0 = ~0u, y1 = 0, n = 0;
          for (uint32_t y = 0; y < blocksY * 4; ++y)
            for (uint32_t x = 0; x < blocksX * 4; ++x)
              if (std::memcmp(texels + (size_t(y) * blocksX * 4 + x) * 4, "\0\0\0\0", 4)) {
                ++n; x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
              }
          if (lines++ < 200)
            fprintf(stderr, "[texstat] masque %08X %ux%u pas %u blocs, tuiles %d : %u non nuls x %u-%u y %u-%u\n", t.address, m.width, m.height,
                    m.pitch_blocks, int(t.tiled), n, x0, x1, y0, y1);
        }
        at = Allocate(nullptr, size, 512);
        std::memcpy(upload_memory_ + at, texels, size);
      } else if (const uint32_t texelBytes = xenos::PackedTexelBytes(t.format)) {
        const uint64_t size = uint64_t(blocksX) * block.size * blocksY * block.height() * texelBytes;
        at = Allocate(nullptr, size, 512);
        uint8_t* texels = ExpandBuffer(size);
        xenos::ExpandPacked(t.format, t.is_signed, untile_buffer_.data(), blocksX, blocksY, texels);
        std::memcpy(upload_memory_ + at, texels, size);
      } else if (scaled.components) {
        const uint64_t count = levelSize * 8 / scaled.bits;
        at = Allocate(nullptr, count * 4, 512);
        ConvertScaled(t, scaled, untile_buffer_.data(), count, reinterpret_cast<float*>(upload_memory_ + at));
        // Diagnostic (DASH_NGPU_TEXSTAT=adresse hex) : valeurs envoyees au GPU, texels pairs du niveau 0, modulo 4.
        static const uint32_t statAddress = [] { const char* e = getenv("DASH_NGPU_TEXSTAT"); return e ? uint32_t(strtoul(e, nullptr, 16)) : 0u; }();
        static int statLines = 0;
        if (statAddress && level == 0 && (t.address & 0x1FFFFFFF) == statAddress && scaled.components != 1 && statLines < 20000) {
          const float* f = reinterpret_cast<const float*>(upload_memory_ + at);
          uint64_t nonzero = 0;
          float mx = 0;
          for (uint64_t k = 0; k < count; ++k) { nonzero += f[k] != 0.0f; mx = std::max(mx, std::fabs(f[k])); }
          ++statLines;
          fprintf(stderr, "[texstat] %08X %ux%u f%u e%u entier %d : %llu/%llu valeurs non nulles, max %g\n", t.address, m.width, m.height,
                  t.format, t.endian, int(t.is_integer), (unsigned long long)nonzero, (unsigned long long)count, mx);
        }
        if (statAddress && level == 0 && ((t.address & 0x1FFFFFFF) == statAddress || (statAddress == 1 && t.width == 320 && t.height == 240 && t.format == 24)) && scaled.components == 1 && statLines < 20000) {
          const float* f = reinterpret_cast<const float*>(upload_memory_ + at);
          uint32_t mod[4] = {}, nonzero = 0;
          for (uint32_t y = 0; y < m.height; y += 2)
            for (uint32_t x = 0; x < m.width; x += 2) {
              const float v = f[size_t(y) * blocksX + x];
              if (v != 0.0f) ++nonzero;
              ++mod[uint32_t(v) & 3];
            }
          ++statLines;
          fprintf(stderr, "[texstat] %08X %ux%u f%u e%u entier %d : texels pairs non nuls %u, mod 4 : %u %u %u %u (premiers %g %g %g %g)\n",
                  t.address, m.width, m.height, t.format, t.endian, int(t.is_integer), nonzero, mod[0], mod[1], mod[2], mod[3], f[0], f[1], f[2], f[3]);
        }
      } else {
        if (guest.offset_bytes) xenos::OffsetBytes(untile_buffer_.data(), levelSize, block.bytes, guest.offset_bytes);
        at = Allocate(nullptr, levelSize, 512);
        std::memcpy(upload_memory_ + at, untile_buffer_.data(), levelSize);
      }
      commands_->copyTextureRegion(
          RenderTextureCopyLocation::Subresource(guest.texture.get(), level, volume ? 0 : slice),
          RenderTextureCopyLocation::PlacedFootprint(upload_, format, m.width, m.height, 1,
                                                     blocksX * block.size, at),
          0, 0, volume ? slice : 0);
    }
  }
  Transition(guest.texture.get(), RenderTextureLayout::SHADER_READ);
  if (reuse) {
    ++stats_[volume ? "PM4 textures re-uploaded in place (3D)" : "PM4 textures re-uploaded in place (2D)"];
    return &guest;
  }
  if (inserted) ++stats_["texture levels " + std::to_string(levels.size())];
  RenderTextureViewDesc view;
  view.format = format;
  view.dimension = volume ? RenderTextureViewDimension::TEXTURE_3D
                   : cube ? RenderTextureViewDimension::TEXTURE_CUBE
                          : RenderTextureViewDimension::TEXTURE_2D;
  view.mipLevels = uint32_t(levels.size());
  // Hote a une ou deux composantes : les autres repetent la derniere, comme la console.
  const uint32_t components = xenos::HostComponents(t.format);
  view.componentMapping = SwizzleMapping(components < 4 ? xenos::ReplicateSwizzle(t.swizzle, components) : t.swizzle);
  guest.view = guest.texture->createTextureView(view);
  WriteSlot(volume ? 2 : cube ? 3 : 1, guest.index, guest.texture.get(), guest.view.get());
  if (inserted) ++stats_[t.stacked ? "textures (stacked 2D as 3D)" : volume ? "textures (3D)" : cube ? "textures (cube)" : "textures (2D)"];
  return &guest;
}

Renderer::Texture& Renderer::CreateSurface(uint64_t key, uint32_t width, uint32_t height, RenderFormat format,
                                           bool depth) {
  Texture& surface = surfaces_[key];
  if (surface.texture) return surface;
  surface.format = format;
  surface.width = width;
  surface.height = height;
  surface.texture = device_->createTexture(depth ? RenderTextureDesc::DepthTarget(width, height, format)
                                                 : RenderTextureDesc::ColorTarget(width, height, format));
  RenderTextureViewDesc view;
  view.format = format;
  view.dimension = RenderTextureViewDimension::TEXTURE_2D;
  view.mipLevels = 1;
  surface.view = surface.texture->createTextureView(view);
  surface.index = 0;
  WriteSlot(1, surface.index, surface.texture.get(), surface.view.get());
  if (depth) {
    // plume views a depth target's depth aspect only: swap in a stencil
    // aspect view under a plume view object.
    surface.stencil_view = surface.texture->createTextureView(view);
    auto* vulkanView = static_cast<VulkanTextureView*>(surface.stencil_view.get());
    VkDevice vkDevice = static_cast<VulkanDevice*>(device_)->vk;
    vkDestroyImageView(vkDevice, vulkanView->vk, nullptr);
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = static_cast<VulkanTexture*>(surface.texture.get())->vk;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    info.subresourceRange = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    vkCreateImageView(vkDevice, &info, nullptr, &vulkanView->vk);
    surface.stencil_index = 0;
    WriteSlot(1, surface.stencil_index, surface.texture.get(), surface.stencil_view.get());
  }
  return surface;
}

// The lowest row the D3D viewport covers.
static uint32_t ViewportBottom(const xenos::DeviceState& state) {
  const float bottom = state.RegF(xenos::reg::PA_CL_VPORT_YOFFSET) +
                       std::fabs(state.RegF(xenos::reg::PA_CL_VPORT_YSCALE));
  return bottom > 0.0f ? uint32_t(std::ceil(bottom)) : 0;
}

// Width of the host surface. Under predicated tiling (MSAA) the surface pitch is
// one tile wide, while the draws and the resolves use the coordinates of the
// whole image (the viewport spans it): the host surface, which is drawn once,
// is as wide as that image, or everything past the first tile is cut off.
static uint32_t SurfaceWidth(const xenos::DeviceState& state, uint32_t pitch, uint32_t tiled_width) {
  if (!((state.Reg(xenos::reg::RB_SURFACE_INFO) >> 16) & 3)) return pitch;
  if (tiled_width) return tiled_width > pitch && tiled_width < 4096 ? tiled_width : pitch;  // ClearCall::surface_width
  const float right = state.RegF(xenos::reg::PA_CL_VPORT_XOFFSET) + std::fabs(state.RegF(xenos::reg::PA_CL_VPORT_XSCALE));
  return right > float(pitch) && right < 4096.0f ? uint32_t(std::ceil(right)) : pitch;
}

// 4x MSAA (RB_SURFACE_INFO bits 16-17 = 2) as a grid of samples: a pixel is 2x2 samples whose EDRAM layout is that of a 1x surface twice as
// wide and tall (Trials Fusion : light passes in 4x at pitch 520, viewport 512x304, on the depth and stencil of the 1x G-buffer at pitch
// 1040 : same tiles, a sample = a 1x pixel, the stencil marking being drawn in 4x and tested in 1x). The host image of such a surface is
// the 1x image of that size (same key), the guest coordinates (viewport, scissor, rects) are scaled by 2: no copy between the two uses.
// The width is the pitch, not the viewport's right edge (SurfaceWidth): the clear draws of the pass run with the previous pass's
// viewport registers (1x 1024 wide), which made the 4x clear target a 2048 wide image of its own.
float Renderer::MsaaGrid(const xenos::DeviceState& state) const {
  static const bool off = getenv("DASH_NGPU_NOMSAAGRID") != nullptr;
  return profile_.msaa_grid && !off && ((state.Reg(xenos::reg::RB_SURFACE_INFO) >> 16) & 3) == 2 && (msaa_grid_ || DataTarget(state) || MsaaAlias(state))
             ? 2.0f
             : 1.0f;
}

// D3D games: the 4x targets of one or two channels (k_16_16, k_16_16_FLOAT, k_32_FLOAT, k_32_32_FLOAT) hold data filtered later (variance
// shadow maps). With one sample per pixel their edges are stair-stepped once sampled (Trials HD shadow atlas). DASH_NGPU_DATAGRID=1
// gives them the sample grid as well; off by default: +40 % GPU time on the desktop, no visible gain measured.
bool Renderer::DataTarget(const xenos::DeviceState& state) const {
  static const bool on = getenv("DASH_NGPU_DATAGRID") != nullptr;
  if (!on) return false;
  const uint32_t format = (state.Reg(xenos::reg::RB_COLOR_INFO) >> 16) & 0xF;
  return !msaa_grid_ && (format == 4 || format == 6 || format == 14 || format == 15);
}

// Pitch that decides the render scale: in samples of the grid, except for the data targets, whose grid is antialiasing and not a larger
// scene (a 512 wide shadow map would pass for the 1024 wide scene: 16 times its pixels at 2560x1440, 11 ms of GPU per frame).
uint32_t Renderer::ScalePitch(const xenos::DeviceState& state, float grid) const {
  const uint32_t pitch = std::max(state.Reg(xenos::reg::RB_SURFACE_INFO) & 0x3FFF, 1u);
  return DataTarget(state) ? pitch : pitch * uint32_t(grid);
}

// D3D games: a 4x surface has its own image at the guest size (a grid would cost four times the pixels), unless it is a view of what the 1x
// surface twice as wide holds: same base and format, owner of the tiles, written in this frame. Trials HD resolves its 1280x672 lighting
// through a 640x336 4x view (reduction by 2, for the luminance and the bloom) and multiplies it by the exposure in that view.
bool Renderer::MsaaAlias(const xenos::DeviceState& state) const {
  if (unscaled_ || msaa_own_) return false;
  const uint32_t color = state.Reg(xenos::reg::RB_COLOR_INFO);
  const uint32_t pitch = 2 * std::max(state.Reg(xenos::reg::RB_SURFACE_INFO) & 0x3FFF, 1u);
  const auto it = surfaces_.find(ColorSurfaceKey(color, pitch, pitch));
  return it != surfaces_.end() && it->second.edram_frame == frame_number_ && edram_owners_[color & 2047] == &it->second;
}

// A clear that leaves Z alone keeps the depth the 1x scene wrote in those tiles, so its 4x view stays on that image: Trials HD clears the
// colour of its 640x336 particle target, then depth-tests smoke, fire and electricity against the scene (else drawn over it).
bool Renderer::KeepsSceneDepth(const ClearCall& call) const {
  if (call.flags & 0x10) return false;
  const uint32_t depth = call.state.Reg(xenos::reg::RB_DEPTH_INFO);
  const uint32_t pitch = 2 * std::max(call.state.Reg(xenos::reg::RB_SURFACE_INFO) & 0x3FFF, 1u);
  const auto it = surfaces_.find(DepthSurfaceKey(depth, pitch, pitch));
  return it != surfaces_.end() && edram_owners_[depth & 2047] == &it->second;
}

uint64_t Renderer::DepthSurfaceKey(uint32_t depth_info, uint32_t scene_pitch, uint32_t width) const {
  return uint64_t(depth_info & 0xFFF) | uint64_t(width) << 16 | 1ull << 63 | uint64_t(SurfaceScale(scene_pitch) * 4.0f) << 40 |
         uint64_t(SurfaceWide(scene_pitch) * 16.0f) << 48;
}

// Formats de meme disposition EDRAM et de meme format hote = une seule image : le jeu change le format d'une cible a la meme base
// en cours de passe (Trials Fusion : 2_10_10_10_FLOAT puis sa variante AS_16_16_16_16, bandes de post-traitement puis ciel) ; une
// image par format guest laissait la seconde passe sur une image vide.
uint64_t Renderer::ColorSurfaceKey(uint32_t color_info, uint32_t scene_pitch, uint32_t width) const {
  const uint32_t format = (color_info >> 16) & 0xF;
  const uint32_t format_class = format == 1 ? 0 : (format == 3 || format == 10 || format == 12) ? 2 : format == 6 ? 4 : format == 7 ? 5 : format;
  return uint64_t(color_info & 0xFFF) | uint64_t(format_class) << 12 | uint64_t(width) << 16 | uint64_t(SurfaceScale(scene_pitch) * 4.0f) << 40 |
         uint64_t(SurfaceWide(scene_pitch) * 16.0f) << 48;
}

// The scene and what works at its size; the small passes stay as they are.
float Renderer::SurfaceScale(uint32_t pitch) const {
  if (unscaled_) return 1.0f;
  return pitch >= profile_.scene_pitch_min && pitch <= profile_.scene_pitch_max ? render_scale_ : 1.0f;
}
float Renderer::SurfaceWide(uint32_t pitch) const {
  if (unscaled_) return 1.0f;
  return pitch >= profile_.scene_pitch_min && pitch <= profile_.scene_pitch_max ? render_wide_ : 1.0f;
}

Renderer::Texture& Renderer::GetColorSurface(const xenos::DeviceState& state, uint32_t target, uint32_t tiled_width) {
  const uint32_t surface = state.Reg(xenos::reg::RB_SURFACE_INFO);
  static constexpr uint32_t kColorInfo[4] = {xenos::reg::RB_COLOR_INFO, 0x2003, 0x2004, 0x2005};  // RB_COLOR{,1,2,3}_INFO
  const uint32_t color = state.Reg(kColorInfo[target & 3]);
  const uint32_t format = (color >> 16) & 0xF;
  const float grid = MsaaGrid(state);
  const uint32_t pitch = std::max(surface & 0x3FFF, 1u) * uint32_t(grid);  // in samples of the grid
  const uint32_t scale_pitch = ScalePitch(state, grid);
  const float scale = SurfaceScale(scale_pitch);
  const uint32_t width = grid > 1.0f ? pitch : SurfaceWidth(state, pitch, tiled_width);
  const uint64_t key = ColorSurfaceKey(color, scale_pitch, width);
  if (target & 3) {  // MRT : sans le cache de la cible 0
    Texture& other = CreateSurface(key, uint32_t(width * scale * SurfaceWide(scale_pitch)), uint32_t(kMaxSurfaceHeight * scale), SurfaceFormat(format), false);
    other.scale = scale * grid;
    other.scale_x = scale * SurfaceWide(scale_pitch) * grid;
    return other;
  }
  if (key != last_color_key_ || !last_color_) {
    last_color_ = &CreateSurface(key, uint32_t(width * scale * SurfaceWide(scale_pitch)),
                                 uint32_t(kMaxSurfaceHeight * scale), SurfaceFormat(format), false);
    last_color_key_ = key;
  }
  last_color_->scale = scale * grid;  // per use: the same image serves the 1x and the 4x views
  last_color_->scale_x = scale * SurfaceWide(scale_pitch) * grid;
  return *last_color_;
}

Renderer::Texture& Renderer::GetDepthSurface(const xenos::DeviceState& state, uint32_t tiled_width) {
  const uint32_t surface = state.Reg(xenos::reg::RB_SURFACE_INFO);
  const uint32_t depth = state.Reg(xenos::reg::RB_DEPTH_INFO);
  const float grid = MsaaGrid(state);
  const uint32_t pitch = std::max(surface & 0x3FFF, 1u) * uint32_t(grid);
  const uint32_t scale_pitch = ScalePitch(state, grid);
  const float scale = SurfaceScale(scale_pitch);
  const uint32_t width = grid > 1.0f ? pitch : SurfaceWidth(state, pitch, tiled_width);
  const uint64_t key = DepthSurfaceKey(depth, scale_pitch, width);
  if (key != last_depth_key_ || !last_depth_) {
    last_depth_ = &CreateSurface(key, uint32_t(width * scale * SurfaceWide(scale_pitch)),
                                 uint32_t(kMaxSurfaceHeight * scale), RenderFormat::D32_FLOAT_S8_UINT, true);
    last_depth_key_ = key;
  }
  last_depth_->scale = scale * grid;
  last_depth_->scale_x = scale * SurfaceWide(scale_pitch) * grid;
  return *last_depth_;
}

bool Renderer::TransferColorBits(Texture& source, Texture& color, Texture& depth, const std::vector<RenderRect>& rects) {
  uint32_t mode;
  if (source.format == RenderFormat::R16G16B16A16_FLOAT && color.format == RenderFormat::R8G8B8A8_UNORM) mode = 7;
  else if (source.format == RenderFormat::R8G8B8A8_UNORM && color.format == RenderFormat::R16G16B16A16_FLOAT) mode = 8;
  else return false;
  Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
  SetTargets(color.texture.get(), nullptr);
  auto& pipeline = pipelines_[uint64_t(color.format) | 1ull << 62];  // the resolves'
  if (!pipeline) {
    RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = resolve_layout_.get();
    desc.vertexShader = resolve_vs_.get();
    desc.pixelShader = resolve_ps_.get();
    desc.renderTargetFormat[0] = color.format;
    desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
    desc.renderTargetCount = 1;
    pipeline = device_->createGraphicsPipeline(desc);
  }
  const ResolvePushConstants push{source.index, mode, 1.0f, 0, 0, 0};
  commands_->setGraphicsPipelineLayout(resolve_layout_.get());
  commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
  main_layout_bound_ = false;
  commands_->setPipeline(pipeline.get());
  commands_->setGraphicsPushConstants(0, &push);
  const RenderViewport viewport(0.0f, 0.0f, float(color.width), float(color.height));
  commands_->setViewports(&viewport, 1);
  // Rows of tiles joined into blocks.
  for (size_t i = 0; i < rects.size();) {
    RenderRect block = rects[i++];
    while (i < rects.size() && rects[i].left == block.left && rects[i].right == block.right && rects[i].top == block.bottom) block.bottom = rects[i++].bottom;
    commands_->setScissors(&block, 1);
    commands_->drawInstanced(3, 1, 0, 0);
  }
  SetTargets(color.texture.get(), depth.texture.get());
  SetMainLayout();  // the draw that follows already asked for it
  ++stats_["EDRAM: color bits handed to another format"];
  return true;
}

void Renderer::TrackEdram(const xenos::DeviceState& state, Texture& color, Texture& depth, bool colorWritten,
                          bool depthWritten, uint32_t height, bool check, bool clears_color) {
  const uint32_t surfaceInfo = state.Reg(xenos::reg::RB_SURFACE_INFO);
  // Draws in a row on the same targets: every tile is already theirs.
  const EdramUse use{&color, &depth, surfaceInfo, state.Reg(xenos::reg::RB_COLOR_INFO),
                     state.Reg(xenos::reg::RB_DEPTH_INFO), height, colorWritten, depthWritten, clears_color};
  // Nor are they when only the height shrinks (the viewport of the draw): the rows already walked are theirs, as long as no tile has changed
  // hands since (edram_version_). Walking all of them again for each of 2000 draws took 5 ms a frame (Trials Evolution, 4x targets).
  if (check && SameEdramUse(use, last_edram_use_)) return;
  const uint32_t pitch = std::max(surfaceInfo & 0x3FFF, 1u);
  const uint32_t msaa = (surfaceInfo >> 16) & 3;
  height = std::min(height, kMaxSurfaceHeight);
  // A tile is 80x16 samples of 32 bits (40x16 of 64); 2x MSAA doubles the
  // rows, 4x the columns too.
  const auto tiles = [&](uint32_t info, bool wide, auto&& visit) {
    const uint32_t tileWidth = (wide ? 40 : 80) / (msaa >= 2 ? 2 : 1);
    const uint32_t tileHeight = 16 / (msaa >= 1 ? 2 : 1);
    const uint32_t columns = (pitch + tileWidth - 1) / tileWidth;
    const uint32_t rows = (height + tileHeight - 1) / tileHeight;
    for (uint32_t row = 0; row < rows; ++row) {
      for (uint32_t column = 0; column < columns; ++column) {
        visit((info + row * columns + column) & 2047, column, row, tileWidth, tileHeight);
      }
    }
  };
  if (colorWritten) {
    const uint32_t info = state.Reg(xenos::reg::RB_COLOR_INFO);
    const uint32_t format = (info >> 16) & 0xF;
    const bool wide = format == 5 || format == 7 || format == 15;  // 64 bits per sample
    const uint64_t layout = (info & 0xFFF) | uint64_t(surfaceInfo & 0x33FFF) << 12 | uint64_t(wide) << 40 | 1ull << 63;
    if (check) {
      // On the GPU those tiles now hold the other surface's data, here this
      // surface's last contents; passes that keep what is in EDRAM (Skate's
      // untiled scene path clears depth only, and foliage writes no alpha)
      // must not get an old frame. Clear them, as the tiled path does.
      std::vector<RenderRect> stale, moved, zeroed, filled;
      uint32_t word = 0;  // of the `filled` tiles
      Texture* source = nullptr;  // color surface with the same layout: its bits are kept
      const bool keepBits = profile_.edram_color_bits && !keep_edram_color_ && !mrt_bound_ && !wide;
      tiles(info & 0xFFF, wide, [&](uint32_t tile, uint32_t column, uint32_t row, uint32_t w, uint32_t h) {
        const Texture* owner = edram_owners_[tile];
        // Cleared to zero through another surface since the last write: this one holds zeros too.
        const bool cleared = edram_zeroed_[tile] && edram_zeroed_[tile] != &color;
        if (!cleared && (!owner || owner == &color || owner == &depth)) return;
        // Cleared to another value (PM4 copy) through a surface of another format: this one reads the same bits.
        if (cleared && edram_words_[tile]) {
          word = edram_words_[tile];
          const int32_t x = int32_t(column * w * color.scale_x), y = int32_t(row * h * color.scale);
          const int32_t right = std::min(int32_t((column + 1) * w * color.scale_x), int32_t(color.width));
          const int32_t bottom = std::min(int32_t((row + 1) * h * color.scale), int32_t(color.height));
          if (x >= right || y >= bottom) return;
          if (!filled.empty() && filled.back().right == x && filled.back().top == y) filled.back().right = right;
          else filled.emplace_back(x, y, right, bottom);
          return;
        }
        if (cleared) owner = &edram_cleared_;
        const bool move = keepBits && owner->edram_layout == layout && owner->width == color.width && owner->height == color.height &&
                          owner->scale == color.scale && owner->scale_x == color.scale_x && (!source || source == owner);
        if (move) source = const_cast<Texture*>(owner);
        std::vector<RenderRect>& list = owner == &edram_cleared_ ? zeroed : move ? moved : stale;
        const int32_t x = int32_t(column * w * color.scale_x), y = int32_t(row * h * color.scale);
        const int32_t right = std::min(int32_t((column + 1) * w * color.scale_x), int32_t(color.width));
        const int32_t bottom = std::min(int32_t((row + 1) * h * color.scale), int32_t(color.height));
        if (x >= right || y >= bottom) return;
        if (!list.empty() && list.back().right == x && list.back().top == y) {
          list.back().right = right;
        } else {
          list.emplace_back(x, y, right, bottom);
        }
      });
      if (!moved.empty() && !TransferColorBits(*source, color, depth, moved)) stale.insert(stale.end(), moved.begin(), moved.end());
      if (!stale.empty() && !keep_edram_color_) {
        commands_->clearColor(0, RenderColor(0.0f, 0.0f, 0.0f, 0.0f), stale.data(), uint32_t(stale.size()));
        ++stats_["EDRAM: color target overwritten by another surface"];
      }
      if (!filled.empty()) FillWithEdramWord(format, word, filled.data(), uint32_t(filled.size()));
      if (!zeroed.empty()) {
        commands_->clearColor(0, RenderColor(0.0f, 0.0f, 0.0f, 0.0f), zeroed.data(), uint32_t(zeroed.size()));
        ++stats_["EDRAM: color cleared by depth writes"];
      }
    }
    tiles(info & 0xFFF, wide, [&](uint32_t tile, uint32_t, uint32_t, uint32_t, uint32_t) { SetEdramOwner(tile, &color); });
    if (color.edram_frame == frame_number_ && (color.edram_layout ^ layout) >> 28 & 3 && !((color.edram_layout ^ layout) & ~(3ull << 28)))
      ++stats_["EDRAM: image seen in MSAA mode " + std::to_string(color.edram_layout >> 28 & 3) + " then " + std::to_string(msaa)];
    color.edram_layout = layout;
    color.edram_frame = frame_number_;
  }
  if (depthWritten) {
    tiles(state.Reg(xenos::reg::RB_DEPTH_INFO) & 0xFFF, false,
          [&](uint32_t tile, uint32_t, uint32_t, uint32_t, uint32_t) { SetEdramOwner(tile, clears_color ? &edram_cleared_ : &depth); });
  }
  last_edram_use_ = use;
  last_edram_use_.version = edram_version_;
}

void Renderer::OwnEdram(const xenos::DeviceState& state, uint32_t target, Texture& color, uint32_t height) {
  static constexpr uint32_t kColorInfoMrt[4] = {xenos::reg::RB_COLOR_INFO, 0x2003, 0x2004, 0x2005};
  const uint32_t surfaceInfo = state.Reg(xenos::reg::RB_SURFACE_INFO), info = state.Reg(kColorInfoMrt[target]);
  const uint32_t pitch = std::max(surfaceInfo & 0x3FFF, 1u), msaa = (surfaceInfo >> 16) & 3, format = (info >> 16) & 0xF;
  height = std::min(height, kMaxSurfaceHeight);
  const bool wide = format == 5 || format == 7 || format == 15;
  const uint32_t tileWidth = (wide ? 40 : 80) / (msaa >= 2 ? 2 : 1), tileHeight = 16 / (msaa >= 1 ? 2 : 1);
  const uint32_t columns = (pitch + tileWidth - 1) / tileWidth, rows = (height + tileHeight - 1) / tileHeight;
  const EdramUse use{&color, nullptr, surfaceInfo, info, 0, height, 1};
  if (SameEdramUse(use, own_edram_use_[target & 3])) return;
  for (uint32_t row = 0; row < rows; ++row)
    for (uint32_t column = 0; column < columns; ++column) SetEdramOwner(((info & 0xFFF) + row * columns + column) & 2047, &color);
  own_edram_use_[target & 3] = use;
  own_edram_use_[target & 3].version = edram_version_;
}

// PM4 copy of tiles not drawn since a clear through another surface: the EDRAM holds that clear word, not this image's last contents
// (Trials Evolution: the translucent-caster map of a view without such casters). Only the copied tiles, and no new mark: the host image may
// be taller than the surface, and marking all of it wrapped around EDRAM onto other surfaces (Trials Fusion: white screen).
void Renderer::FillClearedTiles(const xenos::DeviceState& state, uint32_t target, Texture& color, const int32_t* rect) {
  const uint32_t surfaceInfo = state.Reg(xenos::reg::RB_SURFACE_INFO);
  const uint32_t info = state.Reg(target ? 0x2002 + target : xenos::reg::RB_COLOR_INFO);
  if (Is64BppColor((info >> 16) & 0xF)) return;
  const uint32_t pitch = std::max(surfaceInfo & 0x3FFF, 1u), msaa = (surfaceInfo >> 16) & 3;
  const int32_t w = 80 / (msaa >= 2 ? 2 : 1), h = 16 / (msaa >= 1 ? 2 : 1);
  const uint32_t columns = (pitch + w - 1) / w;
  const int32_t end = std::min(rect[3], int32_t(kMaxSurfaceHeight));
  uint32_t word = 0;
  std::vector<RenderRect> filled;
  for (uint32_t offset = 0; offset < 2048 && int32_t(offset / columns) * h < end; ++offset) {
    const int32_t x = int32_t(offset % columns) * w, y = int32_t(offset / columns) * h;
    const uint32_t tile = ((info & 0xFFF) + offset) & 2047;
    if (x >= rect[2] || x + w <= rect[0] || y + h <= rect[1]) continue;
    if (!edram_words_[tile] || !edram_zeroed_[tile] || edram_zeroed_[tile] == &color) continue;
    word = edram_words_[tile];
    const int32_t left = int32_t(x * color.scale_x), top = int32_t(y * color.scale);
    const int32_t right = std::min(int32_t((x + w) * color.scale_x), int32_t(color.width));
    const int32_t bottom = std::min(int32_t((y + h) * color.scale), int32_t(color.height));
    if (left >= right || top >= bottom) continue;
    if (!filled.empty() && filled.back().right == left && filled.back().top == top) filled.back().right = right;
    else filled.emplace_back(left, top, right, bottom);
  }
  if (filled.empty()) return;
  SetTargets(color.texture.get(), nullptr);
  FillWithEdramWord((info >> 16) & 0xF, word, filled.data(), uint32_t(filled.size()));
}

void Renderer::FillWithEdramWord(uint32_t format, uint32_t word, const RenderRect* rects, uint32_t count) {
  if (Is64BppColor(format)) return;  // the word of a 64 bpp clear is split over two registers: not followed
  float c[4] = {float(word & 0xFF) / 255.0f, float((word >> 8) & 0xFF) / 255.0f, float((word >> 16) & 0xFF) / 255.0f, float(word >> 24) / 255.0f};
  DecodeEdramWord(format, word, c);
  commands_->clearColor(0, RenderColor(c[0], c[1], c[2], c[3]), rects, count);
  ++stats_["EDRAM: color read from another surface's clear"];
}

// A zero clear writes EDRAM, seen by every surface laid over those tiles, not only by the host image it was done on: Trials Evolution clears
// its normal target (RT1) in the normals resolve, then accumulates its particles front to back in another surface at the same base. Without
// this the particle buffer kept every earlier frame and saturated (huge white and black blobs).
void Renderer::MarkEdramCleared(const xenos::DeviceState& state, uint32_t target, const Texture& color, const int32_t* rect, uint32_t bottom,
                                uint32_t word) {
  static const bool enabled = getenv("DASH_NGPU_NOCLEARALIAS") == nullptr;
  if (!enabled) return;
  static constexpr uint32_t kColorInfoMrt[4] = {xenos::reg::RB_COLOR_INFO, 0x2003, 0x2004, 0x2005};
  const uint32_t surfaceInfo = state.Reg(xenos::reg::RB_SURFACE_INFO), info = state.Reg(kColorInfoMrt[target & 3]);
  const uint32_t pitch = std::max(surfaceInfo & 0x3FFF, 1u), msaa = (surfaceInfo >> 16) & 3, format = (info >> 16) & 0xF;
  const bool wide = format == 5 || format == 7 || format == 15;
  const uint32_t tileWidth = (wide ? 40 : 80) / (msaa >= 2 ? 2 : 1), tileHeight = 16 / (msaa >= 1 ? 2 : 1);
  const int32_t left = rect ? rect[0] : 0, top = rect ? rect[1] : 0;
  const int32_t right = rect ? rect[2] : int32_t(pitch), end = int32_t(std::min(rect ? uint32_t(std::max(rect[3], 0)) : bottom, kMaxSurfaceHeight));
  const uint32_t columns = (pitch + tileWidth - 1) / tileWidth, rows = (uint32_t(end) + tileHeight - 1) / tileHeight;
  for (uint32_t row = 0; row < rows; ++row) {
    for (uint32_t column = 0; column < columns; ++column) {
      const int32_t x = int32_t(column * tileWidth), y = int32_t(row * tileHeight);
      if (x >= right || x + int32_t(tileWidth) <= left || y >= end || y + int32_t(tileHeight) <= top) continue;
      const uint32_t tile = ((info & 0xFFF) + row * columns + column) & 2047;
      edram_version_ += edram_zeroed_[tile] != &color || edram_words_[tile] != word;
      edram_zeroed_[tile] = &color;
      edram_words_[tile] = word;
    }
  }
}

// Les tuiles EDRAM de la profondeur appartiennent a une couleur 32 bits (8_8_8_8) de meme taille : sur le materiel, la profondeur
// relit ces bits (D24S8 : profondeur = 24 bits hauts, stencil = octet bas = R ; moities de tuile de 40 echantillons echangees). Passe de classification de dashnui : couleur ecrite
// a la base 0x168 (pas 160) puis test de stencil NOTEQUAL 0 a la meme base. Relecture de la couleur, conversion, envoi dans la
// profondeur ; les tuiles passent ensuite a la profondeur.
// Couleur -> tampon (copie), shader de calcul -> tampons profondeur et stencil, copies dans l'image de profondeur : sans attente.
struct Renderer::AliasGpu {
  bool tried = false, ok = false;
  uint64_t capacity = 0;  // pixels
  VkShaderModule module = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkDescriptorPool pool = VK_NULL_HANDLE;
  VkDescriptorSet set = VK_NULL_HANDLE;
  std::unique_ptr<RenderBuffer> color, depth, stencil;
  VkDevice device = VK_NULL_HANDLE;
  // Le peripherique vit plus longtemps que le moteur et le GPU est au repos (Core::~Core) : un par front et par titre lance.
  ~AliasGpu() {
    if (!device) return;
    vkDestroyDescriptorPool(device, pool, nullptr);
    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
    vkDestroyShaderModule(device, module, nullptr);
  }
};

bool Renderer::AliasColorToDepthGpu(const Texture& owner, Texture& depth, uint32_t width, uint32_t height) {
  if (!alias_gpu_) alias_gpu_ = std::make_shared<AliasGpu>();
  AliasGpu& a = *alias_gpu_;
  VkDevice dev = static_cast<VulkanDevice*>(device_)->vk;
  if (!a.tried) {
    a.tried = true;
    a.device = dev;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(k_alias_depth_cs);
    mi.pCode = reinterpret_cast<const uint32_t*>(k_alias_depth_cs);
    VkDescriptorSetLayoutBinding b[3]{};
    for (uint32_t i = 0; i < 3; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3;
    li.pBindings = b;
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 12};
    if (vkCreateShaderModule(dev, &mi, nullptr, &a.module) != VK_SUCCESS || vkCreateDescriptorSetLayout(dev, &li, nullptr, &a.set_layout) != VK_SUCCESS)
      return false;
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &a.set_layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &a.layout) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, a.module, "main", nullptr};
    ci.layout = a.layout;
    if (vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &a.pipeline) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &a.pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = a.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &a.set_layout;
    if (vkAllocateDescriptorSets(dev, &ai, &a.set) != VK_SUCCESS) return false;
    // Taille fixe (le jeu de descripteurs n'est ecrit qu'une fois) : la plus grande surface EDRAM.
    a.capacity = uint64_t(1280) * 1024;
    a.color = device_->createBuffer(RenderBufferDesc::DefaultBuffer(a.capacity * 4, RenderBufferFlag::STORAGE));
    a.depth = device_->createBuffer(RenderBufferDesc::DefaultBuffer(a.capacity * 4, RenderBufferFlag::STORAGE));
    a.stencil = device_->createBuffer(RenderBufferDesc::DefaultBuffer(a.capacity, RenderBufferFlag::STORAGE));
    VkDescriptorBufferInfo bi[3] = {{static_cast<VulkanBuffer*>(a.color.get())->vk, 0, VK_WHOLE_SIZE},
                                    {static_cast<VulkanBuffer*>(a.depth.get())->vk, 0, VK_WHOLE_SIZE},
                                    {static_cast<VulkanBuffer*>(a.stencil.get())->vk, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = a.set;
      w[i].dstBinding = i;
      w[i].descriptorCount = 1;
      w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[i].pBufferInfo = &bi[i];
    }
    vkUpdateDescriptorSets(dev, 3, w, 0, nullptr);
    a.ok = true;
    fprintf(stderr, "[ngpu] alias couleur -> profondeur sur le GPU (shader de calcul)\n");
  }
  if (!a.ok || uint64_t(owner.width) * owner.height > a.capacity) return false;
  auto* list = static_cast<VulkanCommandList*>(commands_);
  VkCommandBuffer cb = list->vk;
  // Tout acces precedent aux tampons (alias precedent : copies, calcul) avant les ecritures de celui-ci, et inversement.
  auto barrier = [cb] {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    const VkPipelineStageFlags st = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    vkCmdPipelineBarrier(cb, st, st, 0, 1, &mb, 0, nullptr, 0, nullptr);
  };
  Transition(owner.texture.get(), RenderTextureLayout::COPY_SOURCE);
  list->endActiveRenderPass();
  barrier();
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {owner.width, owner.height, 1};
  vkCmdCopyImageToBuffer(cb, static_cast<VulkanTexture*>(owner.texture.get())->vk, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         static_cast<VulkanBuffer*>(a.color.get())->vk, 1, &region);
  barrier();
  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.pipeline);
  vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.layout, 0, 1, &a.set, 0, nullptr);
  const uint32_t params[3] = {width, height, owner.width};
  vkCmdPushConstants(cb, a.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof params, params);
  const uint32_t groups = uint32_t((uint64_t(width) * height + 255) / 256);  // 64 invocations de 4 pixels
  vkCmdDispatch(cb, groups, 1, 1);
  barrier();
  Transition(owner.texture.get(), RenderTextureLayout::SHADER_READ);
  Transition(depth.texture.get(), RenderTextureLayout::COPY_DEST);
  VkBufferImageCopy d{}, st{};
  d.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
  d.imageExtent = {width, height, 1};
  st.imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
  st.imageExtent = {width, height, 1};
  VkImage image = static_cast<VulkanTexture*>(depth.texture.get())->vk;
  vkCmdCopyBufferToImage(cb, static_cast<VulkanBuffer*>(a.depth.get())->vk, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &d);
  vkCmdCopyBufferToImage(cb, static_cast<VulkanBuffer*>(a.stencil.get())->vk, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &st);
  Transition(depth.texture.get(), RenderTextureLayout::DEPTH_WRITE);
  return true;
}

void Renderer::AliasColorToDepth(const xenos::DeviceState& state, Texture& depth) {
  struct Timer {
    Renderer& r;
    StatClock::time_point t0 = StatClock::now();
    ~Timer() { r.alias_ms += StatClock::MsSince(t0); }
  } timer{*this};
  const uint32_t tile = state.Reg(xenos::reg::RB_DEPTH_INFO) & 0xFFF;
  const Texture* owner = edram_owners_[tile];
  if (!owner || owner == &depth || !owner->texture || !depth.texture) {
    if (static const int aliasLog = getenv("DASH_NGPU_ALIASLOG") ? atoi(getenv("DASH_NGPU_ALIASLOG")) : 0; aliasLog) {
      static int lines = 0;
      if (lines++ < aliasLog)
        fprintf(stderr, "[alias] tuile %03X : %s\n", tile, !owner ? "sans proprietaire" : owner == &depth ? "deja la profondeur" : "sans texture");
    }
    return;
  }
  if (owner->format != RenderFormat::R8G8B8A8_UNORM || owner->scale != 1.0f || owner->scale_x != 1.0f || depth.scale != 1.0f ||
      depth.scale_x != 1.0f) {
    ++stats_["EDRAM alias color -> depth: unsupported, format " + std::to_string(int(owner->format)) + " " + std::to_string(owner->width) + "x" +
             std::to_string(owner->height) + " echelle " + std::to_string(owner->scale_x) + "/" + std::to_string(owner->scale) + " -> " +
             std::to_string(depth.width) + "x" + std::to_string(depth.height) + " echelle " + std::to_string(depth.scale) + ", surface " +
             std::to_string(state.Reg(xenos::reg::RB_SURFACE_INFO))];
    return;
  }
  if (owner->width != depth.width) {  // autre pas ou MSAA (dessin #4 de dashnui : pas 320 en 4x sur la couleur 640) : pas de conversion
    ++stats_["EDRAM alias color -> depth: width differs"];
    return;
  }
  ++alias_count;
  const uint32_t width = owner->width, height = std::min(owner->height, depth.height);
  // Sur le GPU (DASH_NGPU_ALIASGPU=0 : relecture par le processeur, attente du GPU et conversion pixel par pixel).
  static const bool alias_gpu = [] { const char* e = getenv("DASH_NGPU_ALIASGPU"); return !(e && e[0] == '0'); }();
  if (alias_gpu && AliasColorToDepthGpu(*owner, depth, width, height)) {
    for (size_t t = 0; t < edram_owners_.size(); ++t)
      if (edram_owners_[t] == owner) edram_owners_[t] = &depth;
    ++edram_version_;
    ++stats_["EDRAM alias color -> depth (stencil, GPU)"];
    return;
  }
  auto readback = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(uint64_t(owner->width) * owner->height * 4));
  Transition(owner->texture.get(), RenderTextureLayout::COPY_SOURCE);
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {owner->width, owner->height, 1};
  vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanTexture*>(owner->texture.get())->vk,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(readback.get())->vk, 1, &region);
  Transition(owner->texture.get(), RenderTextureLayout::SHADER_READ);
  SubmitAndWait();
  const uint8_t* color = static_cast<const uint8_t*>(readback->map());
  const uint64_t depthBytes = uint64_t(width) * height * 4;
  auto upload = device_->createBuffer(RenderBufferDesc::UploadBuffer(depthBytes + uint64_t(width) * height));
  uint8_t* out = static_cast<uint8_t*>(upload->map());
  uint64_t marked = 0;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      // Tuiles de profondeur : les deux moities de 40 echantillons de chaque tuile de 80 sont echangees par rapport a la couleur
      // (dashnui pre-permute la couleur qu'il relit en stencil : colonne de sortie 0-39 <- entree 40-79, etc.).
      const uint32_t swapped = x % 80 < 40 ? x + 40 : x - 40;
      const uint8_t* p = color + (size_t(y) * owner->width + (swapped < owner->width ? swapped : x)) * 4;
      const uint32_t v = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
      const float z = float(v >> 8) / 16777215.0f;
      std::memcpy(out + (size_t(y) * width + x) * 4, &z, 4);
      out[depthBytes + size_t(y) * width + x] = uint8_t(v);
      marked += (v & 0xFF) != 0;
    }
  }
  readback->unmap();
  upload->unmap();
  Transition(depth.texture.get(), RenderTextureLayout::COPY_DEST);
  VkBufferImageCopy regions[2]{};
  regions[0].imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
  regions[0].imageExtent = {width, height, 1};
  regions[1].bufferOffset = depthBytes;
  regions[1].imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
  regions[1].imageExtent = {width, height, 1};
  vkCmdCopyBufferToImage(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanBuffer*>(upload.get())->vk,
                         static_cast<VulkanTexture*>(depth.texture.get())->vk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, regions);
  Transition(depth.texture.get(), RenderTextureLayout::DEPTH_WRITE);
  retired_buffers_.push_back(std::move(upload));
  for (size_t t = 0; t < edram_owners_.size(); ++t)
    if (edram_owners_[t] == owner) edram_owners_[t] = &depth;
  ++edram_version_;
  ++stats_["EDRAM alias color -> depth (stencil)"];
  if (static const bool log = getenv("DASH_NGPU_NUICMDLOG") != nullptr; log && marked)
    ++stats_["EDRAM alias color -> depth: non-zero stencil"];
  if (static const int aliasLog = getenv("DASH_NGPU_ALIASLOG") ? atoi(getenv("DASH_NGPU_ALIASLOG")) : 0; aliasLog) {
    static int lines = 0;
    if (lines++ < aliasLog)
      fprintf(stderr, "[alias] tuile %03X couleur %ux%u -> profondeur %ux%u : %llu stencil non nuls\n", tile, owner->width, owner->height,
              depth.width, depth.height, (unsigned long long)marked);
  }
}

void Renderer::Clear(const ClearCall& call) {
  FlushClears();
  if (unscaled_ != call.unscaled) last_color_ = last_depth_ = nullptr;
  unscaled_ = call.unscaled;  // facades D3D : echelle de scene
  msaa_grid_ = call.unscaled;
  msaa_own_ = (call.flags & 0xF) && !KeepsSceneDepth(call) &&
              (!call.has_rect || (call.rect[0] <= 0 && call.rect[1] <= 0 &&
                                  call.rect[2] >= int32_t(call.state.Reg(xenos::reg::RB_SURFACE_INFO) & 0x3FFF) &&
                                  call.rect[3] >= int32_t(ViewportBottom(call.state))));
  Texture& color = GetColorSurface(call.state, call.color_target, call.surface_width);
  Texture& depth = GetDepthSurface(call.state, call.surface_width);
  msaa_own_ = false;
  SetTargets(color.texture.get(), depth.texture.get());
  RenderRect rect(0, 0, int32_t(color.width), int32_t(color.height));
  if (call.has_rect) {
    rect = RenderRect(int32_t(call.rect[0] * color.scale_x), int32_t(call.rect[1] * color.scale),
                      int32_t(call.rect[2] * color.scale_x), int32_t(call.rect[3] * color.scale));
    // The render area is the image: a rect past it (a resolve of 2048 rows, shadow maps wider than their host surface)
    // is invalid for vkCmdClearAttachments (VUID-00016).
    rect.left = std::clamp(rect.left, 0, int32_t(color.width));
    rect.top = std::clamp(rect.top, 0, int32_t(color.height));
    rect.right = std::clamp(rect.right, rect.left, int32_t(color.width));
    rect.bottom = std::clamp(rect.bottom, rect.top, int32_t(color.height));
  }
  if (static const bool clearLog = getenv("DASH_NGPU_CLEARLOG") != nullptr; clearLog)  // debugging
    fprintf(stderr, "[clear f%llu] flags %X rect %d %d,%d,%d,%d color %g %g %g %g surface %08X color_info %08X %08X %08X %08X mask %08X depth_info %08X -> %ux%u %p\n",
            (unsigned long long)frame_number_, call.flags, call.has_rect, call.rect[0], call.rect[1], call.rect[2], call.rect[3], call.color[0],
            call.color[1], call.color[2], call.color[3], call.state.Reg(xenos::reg::RB_SURFACE_INFO), call.state.Reg(xenos::reg::RB_COLOR_INFO),
            call.state.Reg(0x2003), call.state.Reg(0x2004), call.state.Reg(0x2005), call.state.Reg(xenos::reg::RB_COLOR_MASK),
            call.state.Reg(xenos::reg::RB_DEPTH_INFO), color.width, color.height, (void*)color.texture.get());
  // TrackEdram ne connait que la cible 0 : les tuiles d'une cible 1-3 sont celles de son propre registre, sinon la cible 0 passait a l'image
  // de l'autre et le dessin suivant l'effacait.
  const uint32_t bottom = call.has_rect ? uint32_t(std::max(call.rect[3], 0)) : ViewportBottom(call.state);
  TrackEdram(call.state, color, depth, (call.flags & 0xF) && !call.color_target, call.flags & 0x30, bottom, false);
  if ((call.flags & 0xF) && call.color_target) OwnEdram(call.state, call.color_target, color, bottom);
  if (call.flags & 0xF) {
    commands_->clearColor(0, RenderColor(call.color[0], call.color[1], call.color[2], call.color[3]), &rect, 1);
    if (call.has_edram_word || (!call.color[0] && !call.color[1] && !call.color[2] && !call.color[3]))
      MarkEdramCleared(call.state, call.color_target, color, call.has_rect ? call.rect : nullptr, bottom,
                       call.has_edram_word ? call.edram_word : 0);
  }
  if (call.flags & 0x30) {
    // The Z and stencil arguments: RB_DEPTH_CLEAR in the shadow only follows
    // resolve clears.
    commands_->clearDepthStencil(call.flags & 0x10, call.flags & 0x20, call.depth, call.stencil & 0xFF,
                                 &rect, 1);
  }
  ++stats_["clears"];
  if (backdrop_pending_ && (call.flags & 0xF) && !call.color_target) DrawBackdrop(color, depth);
}

void Renderer::SetBackdrop(const uint32_t* rgba, uint32_t width, uint32_t height) {
  backdrop_.assign(rgba, rgba + size_t(width) * height);
  backdrop_width_ = width;
  backdrop_height_ = height;
  backdrop_pending_ = width && height;
}

void Renderer::DrawBackdrop(Texture& color, Texture& depth) {
  backdrop_pending_ = false;
  if (!backdrop_texture_ || backdrop_texture_width_ != backdrop_width_ || backdrop_texture_height_ != backdrop_height_) {
    if (backdrop_texture_) {
      layouts_.erase(backdrop_texture_.get());
      retired_textures_.push_back(std::move(backdrop_texture_));
      retired_views_.push_back(std::move(backdrop_view_));
    }
    backdrop_texture_width_ = backdrop_width_;
    backdrop_texture_height_ = backdrop_height_;
    backdrop_texture_ = device_->createTexture(
        RenderTextureDesc::Texture2D(backdrop_width_, backdrop_height_, 1, RenderFormat::R8G8B8A8_UNORM));
    RenderTextureViewDesc view;
    view.format = RenderFormat::R8G8B8A8_UNORM;
    view.dimension = RenderTextureViewDimension::TEXTURE_2D;
    view.mipLevels = 1;
    backdrop_view_ = backdrop_texture_->createTextureView(view);
    WriteSlot(1, backdrop_index_, backdrop_texture_.get(), backdrop_view_.get());
  }
  Transition(backdrop_texture_.get(), RenderTextureLayout::COPY_DEST);
  const uint64_t at = Allocate(backdrop_.data(), backdrop_.size() * 4, 512);
  commands_->copyTextureRegion(RenderTextureCopyLocation::Subresource(backdrop_texture_.get(), 0, 0),
                               RenderTextureCopyLocation::PlacedFootprint(upload_, RenderFormat::R8G8B8A8_UNORM, backdrop_width_,
                                                                          backdrop_height_, 1, backdrop_width_, at));
  Transition(backdrop_texture_.get(), RenderTextureLayout::SHADER_READ);
  // The visible part of the surface (1280x720 guest pixels), the image fitted inside it.
  const float screen_w = std::min(float(color.width), 1280.0f * color.scale_x);
  const float screen_h = std::min(float(color.height), 720.0f * color.scale);
  const float fit = std::min(screen_w / backdrop_width_, screen_h / backdrop_height_);
  const float w = backdrop_width_ * fit, h = backdrop_height_ * fit;
  const float x = (screen_w - w) * 0.5f, y = (screen_h - h) * 0.5f;
  SetTargets(color.texture.get(), nullptr);
  auto& pipeline = pipelines_[uint64_t(color.format) | 1ull << 62];  // the resolves'
  if (!pipeline) {
    RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = resolve_layout_.get();
    desc.vertexShader = resolve_vs_.get();
    desc.pixelShader = resolve_ps_.get();
    desc.renderTargetFormat[0] = color.format;
    desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
    desc.renderTargetCount = 1;
    pipeline = device_->createGraphicsPipeline(desc);
  }
  // Mode 5: int2(position * scale) + offset, the texel as it is.
  const ResolvePushConstants push{backdrop_index_, 5, 1.0f / fit, int32_t(-x / fit), int32_t(-y / fit), 0};
  commands_->setGraphicsPipelineLayout(resolve_layout_.get());
  commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
  commands_->setPipeline(pipeline.get());
  commands_->setGraphicsPushConstants(0, &push);
  const RenderViewport viewport(0.0f, 0.0f, float(color.width), float(color.height));
  commands_->setViewports(&viewport, 1);
  const RenderRect area(int32_t(x), int32_t(y), int32_t(x + w), int32_t(y + h));
  commands_->setScissors(&area, 1);
  commands_->drawInstanced(3, 1, 0, 0);
  main_layout_bound_ = false;
  bound_pipeline_ = nullptr;
  has_bound_viewport_ = has_bound_bias_ = false;
  SetTargets(color.texture.get(), depth.texture.get());
  ++stats_["host backdrops drawn"];
}

void Renderer::RetireResolved(Texture& dest) {
  // Still referenced by recorded commands: keep it until the frame ends.
  for (auto it = framebuffers_.begin(); it != framebuffers_.end();) {
    if (it->first.first == dest.texture.get()) {
      retired_framebuffers_.push_back(std::move(it->second));
      it = framebuffers_.erase(it);
    } else {
      ++it;
    }
  }
  if (current_targets_.first == dest.texture.get()) current_targets_ = {};
  layouts_.erase(dest.texture.get());
  retired_textures_.push_back(std::move(dest.texture));
  retired_views_.push_back(std::move(dest.view));
  for (auto& [swizzle, entry] : dest.swizzled_views) retired_views_.push_back(std::move(entry.first));
  // Les emplacements du tas de descripteurs sont lus par le GPU a l'execution, pas a l'enregistrement : reutiliser l'emplacement pour une
  // autre texture dans la meme image faisait voir la derniere aux dessins deja enregistres (une adresse resolue plusieurs fois a des
  // tailles differentes, Trials Fusion : scene HDR 1024x608 puis 512x304, 256x152...). Rendus apres la fin de l'image.
  if (dest.index) retired_slots_.emplace_back(1, dest.index);
  for (const auto& [swizzle, entry] : dest.swizzled_views)
    if (entry.second) retired_slots_.emplace_back(1, entry.second);
  dest.index = 0;
  dest.swizzled_views.clear();
}

Renderer::Texture* Renderer::ResolvedPart(uint32_t key, bool depth) {
  auto it = resolved_.find(key);
  if (it == resolved_.end() || !it->second.texture || it->second.pm4) return nullptr;
  if (watcher_ && watcher_->Dirty(key & 0x1FFFF000, it->second.resolved_size, it->second.watch_stamp)) {
    for (const uint32_t tag : {0u, 0x80000000u, 0x40000000u})
      if (auto stale = resolved_.find(key | tag); stale != resolved_.end()) {
        RetireResolved(stale->second);
        resolved_.erase(stale);
      }
    ++texture_generation_;
    ++stats_["resolved textures overwritten by the game"];
    return nullptr;
  }
  // A plain copy to the address of a group of 3D slices, later than this one: other use of the memory.
  if (key & 0x1E0)
    if (auto plain = resolved_.find(key & 0xFFFFF000); plain != resolved_.end() && plain->second.serial > it->second.serial) return nullptr;
  if (!depth) return &it->second;
  auto copy = resolved_.find(key | 0x80000000u);
  return copy != resolved_.end() && copy->second.texture ? &copy->second : nullptr;
}

void Renderer::ConvertResolved(Texture& source, RenderFormat format, uint32_t width, uint32_t height, float scale_x, float scale, Texture& out) {
  out.format = format;
  out.width = width;
  out.height = height;
  out.texture = device_->createTexture(RenderTextureDesc::ColorTarget(width, height, format));
  Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
  SetTargets(out.texture.get(), nullptr);
  auto& pipeline = pipelines_[uint64_t(format) | 1ull << 62];
  if (!pipeline) {
    RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = resolve_layout_.get();
    desc.vertexShader = resolve_vs_.get();
    desc.pixelShader = resolve_ps_.get();
    desc.renderTargetFormat[0] = format;
    desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
    desc.renderTargetCount = 1;
    pipeline = device_->createGraphicsPipeline(desc);
  }
  // Mode 5: the texel under the center of the pixel, one ratio for both axes; the wide scene is only wider (scale_x), so its excess is cut.
  if (source.scale_x * scale != source.scale * scale_x) ++stats_["resolved part converted with a wrong width (widened scene)"];
  ResolvePushConstants push{source.index, 5, source.scale / scale, 0, 0, 0};
  commands_->setGraphicsPipelineLayout(resolve_layout_.get());
  commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
  main_layout_bound_ = false;
  commands_->setPipeline(pipeline.get());
  commands_->setGraphicsPushConstants(0, &push);
  const RenderViewport viewport(0.0f, 0.0f, float(width), float(height));
  const RenderRect scissor(0, 0, int32_t(width), int32_t(height));
  commands_->setViewports(&viewport, 1);
  commands_->setScissors(&scissor, 1);
  commands_->drawInstanced(3, 1, 0, 0);
}

static uint64_t CompositeKey(const xenos::TextureFetch& t) {
  const uint32_t fields[] = {t.format,    t.endian,  t.tiled, t.pitch,  t.address, t.mip_address, t.mip_max_level,
                             t.dimension, t.stacked, t.width, t.height, t.depth,   t.swizzle};
  return XXH3_64bits(fields, sizeof(fields));
}

uint32_t Renderer::ComposeForTest(const xenos::TextureFetch& t) {
  if (t.format == 22 || t.format == 23) depth_fetched_ = true;
  const Texture* composed = ComposeResolved(t);
  return composed ? std::max(composed->levels, 1u) : 0;
}

bool Renderer::ReadComposed(const xenos::TextureFetch& t, uint32_t level, uint32_t slice, std::vector<uint8_t>& texels, uint32_t& width,
                            uint32_t& height, RenderFormat& format) {
  auto it = composites_.find(CompositeKey(t));
  if (it == composites_.end() || level >= it->second.levels) return false;
  format = it->second.format;
  return ReadHostTexture(it->second, texels, width, height, level, slice);
}

Renderer::Texture* Renderer::ComposeResolved(const xenos::TextureFetch& t) {
  const bool volume = t.dimension == 2 || t.stacked, cube = t.dimension == 3;
  if (t.dimension == 0 || (t.dimension == 2 && !sliced_resolves_) || (t.address & 0xFFF)) return nullptr;
  // The first level after the base starts at the mip address: a mipmapped 2D texture without an image there is a plain one.
  if (!volume && !cube && (!t.mip_address || !t.mip_max_level || !resolved_.count(t.mip_address))) return nullptr;
  std::vector<xenos::MipLevel> levels = xenos::ResolvableLevels(t);
  if (levels.empty()) return nullptr;
  const uint32_t slices = xenos::PartSlices(t);
  const bool depth = t.format == 22 || t.format == 23;
  std::vector<Texture*> parts(levels.size() * slices, nullptr);
  Texture* first = nullptr;
  size_t used = 0;  // levels up to the last with an image; a tail or levels never resolved are left out, not read as noise
  for (size_t level = 0; level < levels.size(); ++level)
    for (uint32_t slice = 0; slice < slices; ++slice) {
      const xenos::MipLevel& m = levels[level];
      const uint32_t key = xenos::PartAddress(t, m, slice) | (t.dimension == 2 ? ((slice & 7) + 1) << 5 : 0);
      Texture* part = ResolvedPart(key, depth);
      if (!part) continue;
      if (part->width < uint32_t(m.width * part->scale_x) || part->height < uint32_t(m.height * part->scale) ||
          uint32_t(part->width / part->scale_x) > std::max(m.pitch_blocks, m.width)) {
        ++stats_["resolved part of another size ignored"];
        continue;
      }
      parts[level * slices + slice] = part;
      if (!first) first = part;
      used = level + 1;
    }
  if (!first || (!volume && !cube && used < 2)) return nullptr;
  const RenderFormat format = first->format;
  const float scale = first->scale, scale_x = first->scale_x;
  // Parts the game loaded itself: from guest memory, if its host image is comparable.
  Texture* memory = nullptr;
  if (std::count(parts.begin(), parts.begin() + used * slices, nullptr) && scale == 1.0f && scale_x == 1.0f && !depth &&
      !TextureScaling(t).components && TextureFormat(t) == format) {
    memory = GetGuestTexture(t);
    if (memory && (memory->format != format || memory->width != t.width || memory->height != t.height || memory->offset_bytes)) memory = nullptr;
  }
  const auto missing = [&](size_t level, uint32_t slice) { return !parts[level * slices + slice] && !(memory && level < memory->levels); };
  for (size_t level = 1; level < used; ++level)
    for (uint32_t slice = 0; slice < slices; ++slice)
      if (missing(level, slice)) used = level;
  const uint32_t width = uint32_t(t.width * scale_x), height = uint32_t(t.height * scale);
  used = std::min<size_t>(used, xenos::Log2Ceil(std::max(width, height) + 1));

  Texture& out = composites_[CompositeKey(t)];
  out.last_used = frame_number_;
  const uint32_t dimension = volume ? 2u : cube ? 3u : 1u;
  const bool same = out.texture && out.format == format && out.width == width && out.height == height && out.levels == used;
  if (!same) {
    out.dimension = dimension;
    RetireGuest(out);
    out.format = format;
    out.width = width;
    out.height = height;
    out.depth = volume ? slices : 1;
    out.levels = uint32_t(used);
    out.texture = device_->createTexture(volume ? RenderTextureDesc::Texture3D(width, height, slices, 1, format)
                                                : RenderTextureDesc::Texture(RenderTextureDimension::TEXTURE_2D, width, height, 1, uint32_t(used), cube ? 6 : 1,
                                                                             format, cube ? RenderTextureFlag::CUBE : RenderTextureFlag::NONE));
    RenderTextureViewDesc view;
    view.format = format;
    view.dimension = volume ? RenderTextureViewDimension::TEXTURE_3D : cube ? RenderTextureViewDimension::TEXTURE_CUBE : RenderTextureViewDimension::TEXTURE_2D;
    view.mipLevels = uint32_t(used);
    view.componentMapping = SwizzleMapping(t.swizzle);
    out.view = out.texture->createTextureView(view);
    WriteSlot(dimension, out.index, out.texture.get(), out.view.get());
    out.gpu_serials.assign(used * slices, 0);
    ++texture_generation_;
    ++stats_[cube ? "cube maps composed from resolves" : volume ? "3D textures composed from resolves" : "mipmapped textures composed from resolves"];
  }
  out.scale = scale;
  out.scale_x = scale_x;
  out.linear_stored = first->linear_stored;
  constexpr uint64_t kBlack = ~0ull;
  for (size_t level = 0; level < used; ++level)
    for (uint32_t slice = 0; slice < slices; ++slice) {
      Texture* part = parts[level * slices + slice];
      const bool black = missing(level, slice);
      // What the game loaded: told apart by content. Never the serial of an image, which counts up from 1.
      const uint64_t serial = part ? part->serial : black ? kBlack : memory->content_hash | 1ull << 63;
      if (part) part->in_composite = true;
      uint64_t& stored = out.gpu_serials[level * slices + slice];
      if (stored == serial) continue;
      stored = serial;
      const uint32_t w = std::max(width >> level, 1u), h = std::max(height >> level, 1u);
      const RenderTextureCopyLocation to = RenderTextureCopyLocation::Subresource(out.texture.get(), uint32_t(level), volume ? 0 : slice);
      const uint32_t z = volume ? slice : 0;
      if (black) {
        const uint64_t row = (uint64_t(w) * RenderFormatSize(format) + 255) & ~255ull, at = Allocate(nullptr, row * h, 512);
        std::memset(upload_memory_ + at, 0, row * h);
        Transition(out.texture.get(), RenderTextureLayout::COPY_DEST);
        commands_->copyTextureRegion(to, RenderTextureCopyLocation::PlacedFootprint(upload_, format, w, h, 1, uint32_t(row / RenderFormatSize(format)), at), 0, 0, z);
        ++stats_["parts of a composed texture neither resolved nor readable (black)"];
        continue;
      }
      Texture converted;
      Texture* source = part ? part : memory;
      if (part && (part->format != format || part->scale != scale || part->scale_x != scale_x)) {
        ConvertResolved(*part, format, w, h, scale_x, scale, converted);
        source = &converted;
        ++stats_["resolved parts converted for a composed texture"];
      }
      const bool inside = source == memory;  // one texture of the same shape, not one image per part
      const uint32_t front = inside && volume ? slice : 0;
      const RenderBox box(0, 0, int32_t(w), int32_t(h), int32_t(front), int32_t(front + 1));
      Transition(source->texture.get(), RenderTextureLayout::COPY_SOURCE);
      Transition(out.texture.get(), RenderTextureLayout::COPY_DEST);
      commands_->copyTextureRegion(to, RenderTextureCopyLocation::Subresource(source->texture.get(), inside ? uint32_t(level) : 0, inside && !volume ? slice : 0), 0, 0,
                                   z, &box);
      if (source == &converted) RetireResolved(converted);
      else Transition(source->texture.get(), RenderTextureLayout::SHADER_READ);
      ++stats_[part ? "resolved parts copied into a composed texture" : "parts of a composed texture from guest memory"];
    }
  Transition(out.texture.get(), RenderTextureLayout::SHADER_READ);
  return &out;
}

// Bits per texel of a resolve destination (GPUTEXTUREFORMAT). Unlisted formats: 32, the common case.
static uint32_t ResolveDestBits(uint32_t format) {
  switch (format) {
    case 61: return 4;                                          // DXT3A_AS_1_1_1_1: 8 bytes per 4x4 block (dashnui masks)
    case 2: case 8: return 8;                                   // k_8, k_8_A
    case 3: case 4: case 5: case 10: case 15: case 24: case 30: return 16;  // 1555, 565, 655, 8_8, 4444, 16, 16_FLOAT
    case 26: case 32: case 34: case 37: return 64;              // 16_16_16_16(_FLOAT), 32_32(_FLOAT)
    case 35: case 38: return 128;                               // 32_32_32_32(_FLOAT)
    default: return 32;
  }
}

void Renderer::KeepResolved(uint32_t address, uint32_t guest_format) {
  auto it = resolved_.find(address & 0xFFFFF000);
  if (it == resolved_.end()) return;
  it->second.pm4_guest_format = guest_format;
  // La re-ecriture vient d'etre signalee au surveillant : nouvelle reference, sinon la texture serait jugee ecrasee par le jeu.
  if (watcher_) it->second.watch_stamp = watcher_->Watch(address & 0x1FFFFFFF, it->second.resolved_size);
  ++stats_["PM4 resolved textures kept (equivalent guest copy)"];
}

void Renderer::ForgetResolved(uint32_t address) {
  auto it = resolved_.find(address & 0xFFFFF000);
  if (it == resolved_.end()) return;
  RetireResolved(it->second);
  resolved_.erase(it);
  ++texture_generation_;
  ++stats_["PM4 resolved textures replaced by the guest copy"];
}

void Renderer::ForgetTileImages(uint32_t address) {
  const auto images = tile_images_.find(address);
  if (images == tile_images_.end()) return;
  for (uint32_t tile = 0; tile < 16; ++tile)
    for (const uint32_t tag : {0u, 0x80000000u, 0x40000000u})
      if (auto stale = images->second >> tile & 1 ? resolved_.find(address | tag | (tile + 1)) : resolved_.end(); stale != resolved_.end()) {
        RetireResolved(stale->second);
        resolved_.erase(stale);
      }
  tile_images_.erase(images);
  ++texture_generation_;
}

void Renderer::Resolve(const ResolveCall& call) {
  GpuProfScope gpuprof(this, 1ull << 63 | (call.state.Reg(0x2319) & 0xFFFFF000));
  // Frontal PM4 (dashnui) : surfaces sans echelle de scene ; la cle de surface (echelle comprise) change, d'ou last_* oublies.
  if (unscaled_ != call.unscaled) last_color_ = last_depth_ = nullptr;
  unscaled_ = call.unscaled;
  msaa_grid_ = call.unscaled;
  const bool depth = call.flags & 4;
  Texture& source = depth ? GetDepthSurface(call.state) : GetColorSurface(call.state, call.color_target);
  uint32_t address = call.state.Reg(0x2319) & 0xFFFFF000;  // RB_COPY_DEST_BASE
  // RB_COPY_DEST_PITCH ; destination en blocs 4x4 (k_DXT3A_AS_1_1_1_1, 61 : masques de dashnui) : pas et hauteur en blocs,
  // la source en pixels (160x120 pour 64x30 blocs dont 40 utiles) -> x4.
  const uint32_t destFormat = (call.state.Reg(0x231B) >> 7) & 0x3F;
  const uint32_t destBlock = call.unscaled && !(call.flags & 4) && destFormat == 61 ? 4u : 1u;
  const uint32_t destPitch = (call.state.Reg(0x231A) & 0x3FFF) * destBlock;
  const uint32_t destHeight = ((call.state.Reg(0x231A) >> 16) & 0x3FFF) * destBlock + call.dest_base_rows;
  address -= call.dest_base_offset;
  int32_t rect[4] = {0, 0, int32_t(destPitch), int32_t(destHeight)};
  if (call.has_rect) std::copy(call.rect, call.rect + 4, rect);
  if (call.unscaled && !depth) FillClearedTiles(call.state, call.color_target, source, rect);
  // The source rect is in surface coordinates; the destination point (or
  // the rect's origin) is where it lands. RB_COPY_DEST_PITCH's height counts
  // from that point (predicated tiling resolves the bands one by one).
  int32_t x = call.has_dest_point ? call.dest_x : rect[0];
  int32_t y = call.has_dest_point ? call.dest_y : rect[1];
  // A crop (the avatar editor's item thumbnails): the destination point lies in a tall texture whose rows are as wide as the
  // crop, but the point's x is that of the source (96, for a 128 pitch): the rect overflows the pitch. The hardware writes
  // whole 32x32 tiles in memory order, tile (y / 32) * pitch tiles + x / 32 first, and so the data is a standalone image that
  // starts at that tile: the game fetches it there, as a texture of the crop's size.
  const uint32_t cropWidth = uint32_t(rect[2] - rect[0]), cropHeight = uint32_t(rect[3] - rect[1]);
  bool crop = false;
  if (!depth && !call.dest_width && x >= 0 && y >= 0 && x % 32 == 0 && y % 32 == 0 && destPitch % 32 == 0 && destPitch &&
      uint32_t(x) + cropWidth > destPitch && cropWidth <= destPitch) {
    crop = true;
    crop_source_ = &source;
    address += ((uint32_t(y) / 32) * (destPitch / 32) + uint32_t(x) / 32) * 0x1000;
    x = y = 0;
    ++stats_["resolves of a crop (tile stream)"];
    if (static const bool log = std::getenv("DASH_NGPU_RESOLVELOG") != nullptr; log)
      std::fprintf(stderr, "[resolve-crop] dest %08X (%ux%u) from point %d,%d\n", address, cropWidth, cropHeight, call.dest_x, call.dest_y);
  }
  // Textures are sampled with normalized coordinates, so the host texture has
  // the size the game fetches it at: the destination pitch, unless that is
  // just the width padded to 32 texels.
  const uint32_t rectWidth = uint32_t(rect[2] - rect[0]);
  // Copie PM4 partielle (RECT = fenetre de scissor de la copie, XdFrontPm4Copy) plus petite que la destination d'au moins une tuile : image hote
  // de la seule region (a l'origine du pas de destination), pas une image pitch x hauteur dont le reste serait du bruit. Trials Fusion :
  // la table de pages de la memoire virtuelle (2048x2048 k_1_5_5_5) est mise a jour par morceaux de 8x8 a 256x256 texels, la base de chaque copie
  // etant deja decalee a la tuile visee.
  const bool partial = call.unscaled && call.has_rect && !depth && !crop && !call.has_dest_point && rect[0] == 0 && rect[1] == 0 &&
                       rect[2] > 0 && rect[3] > 0 && !getenv("DASH_NGPU_NOPARTIALRESOLVE");
  const bool partialW = partial && ((uint32_t(rect[2]) + 31) & ~31u) < destPitch;
  const bool partialH = partial && ((uint32_t(rect[3]) + 31) & ~31u) < destHeight;
  const uint32_t width = call.dest_width ? call.dest_width : partialW ? rectWidth : crop ? cropWidth : (rect[0] == 0 && destPitch == ((rectWidth + 31) & ~31u)) ? rectWidth : destPitch;
  // Predicated tiling resolves the tiles of one image into the same texture: the destination height is
  // then the image's, and the tile's point lies inside it. Otherwise it counts from the point.
  const uint32_t height = call.dest_width ? call.dest_height : call.tile_height ? call.tile_height : partialH ? uint32_t(rect[3]) : crop ? cropHeight : uint32_t(y) + uint32_t(rect[3] - rect[1]) <= destHeight ? destHeight : uint32_t(y) + destHeight;
  RenderFormat format = source.format;
  // D3D color resolve of a 4x view of a 1x image (MsaaAlias): the mean of the samples, at the size of the texture (modes 9 and 10).
  // PM4 copy of a 4x MSAA surface drawn on the sample grid, averaging its samples (RB_COPY_CONTROL sample select >= 4): guest size too.
  // Kept at the host size, no fetch could use the image and read the guest memory, never written (Trials HD HDR: black scene).
  const bool pm4_average = call.unscaled && !depth && source.scale == 2.0f && source.scale_x == 2.0f &&
                           ((call.state.Reg(xenos::reg::RB_SURFACE_INFO) >> 16) & 3) == 2 && ((call.state.Reg(0x2318) >> 4) & 7) >= 4;
  const float mean = pm4_average ? 2.0f : !depth && !call.unscaled ? MsaaGrid(call.state) : 1.0f;
  const float scale = source.scale / mean, scaleX = source.scale_x / mean;
  const uint32_t hostWidth = uint32_t(width * scaleX), hostHeight = uint32_t(height * scale);
  ResolvePushConstants push{source.index, 0, 1.0f, int32_t((rect[0] - x) * source.scale_x), int32_t((rect[1] - y) * source.scale),
                            source.stencil_index};
  const uint32_t k1616Format = call.dest_format ? call.dest_format : destFormat;
  // PM4 color copy : RB_COPY_DEST_INFO exponent bias still to apply to what the destination image holds.
  int32_t copy_bias = call.unscaled && !depth ? int32_t(call.state.Reg(0x231B) << 10) >> 26 : 0;
  // D3DRESOLVE_EXPONENTBIAS (bits 26-31, signed) of the D3D call: color * 2^bias. The scene of UE3 games (Kinect Adventures!) is resolved at
  // -3, then multiplied by 8 by the shaders that read it. PM4 copies build their own flags, their bias is in RB_COPY_DEST_INFO (below).
  if (!depth && !call.unscaled) push.scale = std::ldexp(1.0f, int32_t(call.flags) >> 26);
  // D3D call: the copy converts to the format of the destination texture and swaps red and blue when its swizzle is ARGB. Trials HD resolves its
  // 2_10_10_10_FLOAT lighting to A8R8G8B8 textures: kept in floats and unswapped, the image was read back with red and blue exchanged.
  // Same for a PM4 copy to k_8_8_8_8 (RB_COPY_DEST_INFO, bit 24: red and blue swapped): kept in floats it covered nothing and the fetch
  // read the guest memory, never written (Trials HD's tone-mapped scene).
  const bool toUnorm8 = !depth && format == RenderFormat::R16G16B16A16_FLOAT &&
                        (call.unscaled ? destFormat == 6 && !((call.state.Reg(0x231B) >> 13) & 7) : call.dest_format == 6);
  const bool toUnorm8Swap = call.unscaled ? (call.state.Reg(0x231B) >> 24) & 1 : call.dest_swap_rb;
  if (depth) {
    format = RenderFormat::R8G8B8A8_UNORM;
    push.mode = 1;
  } else if (toUnorm8 || (!call.unscaled && call.dest_format && format == RenderFormat::R16G16B16A16_FLOAT)) {
    if (toUnorm8) format = RenderFormat::R8G8B8A8_UNORM;
    push.mode = (toUnorm8 ? toUnorm8Swap : call.dest_swap_rb) ? 3 : 0;
  } else if (format == RenderFormat::R8G8B8A8_UNORM && !call.unscaled && call.dest_format && call.dest_format != 6) {
    // D3D copy of an 8-bit target into another format: red and blue as the swizzle of the texture says, RB_COPY_DEST_INFO not being about k_8_8_8_8.
    push.mode = call.dest_swap_rb ? 3 : 0;
    ++stats_["resolves (8-bit target to format " + std::to_string(call.dest_format) + (call.dest_swap_rb ? ", swapped)" : ")")];
  } else if (format == RenderFormat::R8G8B8A8_UNORM) {
    // Copie k_8_8_8_8 sans echange R/B (RB_COPY_DEST_INFO bit 24 nul, ex. image de requetes VT de Trials Fusion lue par le CPU) : couleur telle
    // quelle (x = rouge) ; avec echange (copies A8R8G8B8 de D3D), ordre memoire x = bleu.
    push.mode = (destFormat == 6 && !((call.state.Reg(0x231B) >> 24) & 1) && !getenv("DASH_NGPU_RESOLVE_SWAP8888")) ? 0 : 3;
  } else if (format == RenderFormat::R16G16_FLOAT && k1616Format != 30 && k1616Format != 31) {
    // A resolve converts: the EDRAM value (fixed point, -32..32) is written
    // in the destination format, here the unsigned normalized 16_16 the
    // game fetches it as (shadow depth and mask in 0..1). A float destination
    // (16_FLOAT, 16_16_FLOAT) keeps the float values: Trials Fusion's log
    // luminance is negative, and clamping it to 0 blew up the exposure.
    // Sauf cible relue en entier signe (chaine de luminance, voir ResolvedPass) : valeurs negatives gardees.
    // D3D call, signed k_16_16 destination (D3DFMT_G16R16_SIGNED_INTEGER) : the texture is read back with its exp_adjust, so the image holds
    // what the fetch returns, color * 2^(bias + exp_adjust). Trials HD's variance shadow maps (cleared to (32, 1), bias +10, exp_adjust -15)
    // were saturated to 1 by the UNORM image, and the lighting with them.
    if (!call.unscaled && call.dest_format == 25 && call.dest_signed) {
      push.scale = std::ldexp(push.scale, call.dest_exp_adjust);
      ++stats_["resolves (signed k_16_16)"];
    } else if (!(destFormat == 25 && signed_k1616_.count(address & 0xFFFFF000))) {
      // The copy applies its exponent bias before converting: the UNORM image clamps to 0..1, so it must hold the biased value.
      // dashnui renders its k_16_16 depth pyramid with a target bias of +5 (g_ColorScale) and resolves it with -5: clamped first, the
      // image kept at most 1/32 and no player was tracked. Other number types keep the float image, biased when written back.
      const uint32_t number_type = (call.state.Reg(0x231B) >> 13) & 7;
      if (!copy_bias) {
        format = RenderFormat::R16G16_UNORM;
      } else if (number_type == 0) {
        format = RenderFormat::R16G16_UNORM;
        push.scale = std::ldexp(push.scale, copy_bias);
        copy_bias = 0;
        if (call.bias_applied) *call.bias_applied = true;
      }
    }
  }

  // k_2_10_10_10 copy kept in floats, k_8_8_8_8 copy of a float target: the exponent bias goes into the image, which then stands for the
  // memory copy (a 2_10_10_10 fetch clamps it, mode 11 of the resolve shader).
  if (copy_bias && !((call.state.Reg(0x231B) >> 13) & 7) && ((destFormat == 7 && format == RenderFormat::R16G16B16A16_FLOAT) || toUnorm8)) {
    push.scale = std::ldexp(push.scale, copy_bias);
    copy_bias = 0;
    if (call.bias_applied) *call.bias_applied = true;
  }

  // PM4 copy of a colour target to k_8 with RB_COPY_DEST_INFO bit 24: D3D's copy into a D3DFMT_A8 texture (fetch 000X), which takes the
  // alpha. Trials Evolution draws the shape mask of its bike list with black textures (alpha only): taking red or blue, the list vanished.
  if (call.unscaled && !depth && destFormat == 2 && ((call.state.Reg(0x231B) >> 24) & 1) &&
      (format == RenderFormat::R8G8B8A8_UNORM || format == RenderFormat::R16G16B16A16_FLOAT)) {
    push.mode = 12;
    ++stats_["resolves (k_8 copy of alpha)"];
  }

  if (mean > 1.0f) {
    push.mode = push.mode == 3 ? 10 : push.mode == 12 ? 13 : 9;
    std::memcpy(&push.stencil_index, &push.scale, sizeof(float));
    push.scale = mean;
    ++stats_[pm4_average ? "resolves (PM4 4x samples averaged)" : "resolves (4x view of a 1x image)"];
  }

  if (static const bool resolveLog = getenv("DASH_NGPU_RESOLVELOG") != nullptr; resolveLog)  // debugging
    fprintf(stderr, "[resolve f%llu] dest %08X pitch %u height %u rect %d,%d,%d,%d point %d,%d -> %ux%u %s source %ux%u fmt %u flags %X dest_format %u%s%s e%d tile %d%s\n",
            (unsigned long long)frame_number_, address, destPitch, destHeight, rect[0], rect[1], rect[2], rect[3], x, y, width, height,
            depth ? "depth" : "color", source.width, source.height, unsigned(source.format), call.flags, call.dest_format,
            call.dest_swap_rb ? " swap" : "", call.dest_signed ? " signed" : "", call.dest_exp_adjust, call.tile, call.tile_height ? " local" : "");
  if (static const bool resolveLog3 = getenv("DASH_NGPU_RESOLVELOG") != nullptr; resolveLog3 && depth)
    fprintf(stderr, "[resolvedepth f%llu] dest %08X unscaled %d crop %d x %d y %d scale %g scaleX %g host %ux%u\n", (unsigned long long)frame_number_, address, int(call.unscaled), int(crop), x, y, scale, scaleX, hostWidth, hostHeight);
  if (static const bool resolveLog2 = getenv("DASH_NGPU_RESOLVELOG") != nullptr; resolveLog2)
    fprintf(stderr, "[resolveimg f%llu] dest %08X source img %u\n", (unsigned long long)frame_number_, address, source.index);
  if (static const bool resolveRegs = getenv("DASH_NGPU_RESOLVELOG") != nullptr && getenv("DASH_NGPU_RESOLVEREGS"); resolveRegs)
    fprintf(stderr, "[resolveregs] SURF %08X COLOR %08X DEPTH %08X COPY_CONTROL %08X DEST_BASE %08X PITCH %08X INFO %08X 231C %08X 231D %08X 2318 %08X\n", call.state.Reg(xenos::reg::RB_SURFACE_INFO), call.state.Reg(xenos::reg::RB_COLOR_INFO), call.state.Reg(xenos::reg::RB_DEPTH_INFO), call.state.Reg(0x2318), call.state.Reg(0x2319),
            call.state.Reg(0x231A), call.state.Reg(0x231B), call.state.Reg(0x231C), call.state.Reg(0x231D), call.state.Reg(0x2317));
  // Tile-local copy: its own image, for the draws of that tile. A copy for no particular tile replaces those of all.
  if (call.tile_height) {
    tile_images_[address] |= 1u << call.tile;
    ++stats_["resolves (tile-local image)"];
  } else if (call.tile < 0 && !tile_images_.empty()) {
    ForgetTileImages(address);
  }
  const uint32_t image = (call.tile_height ? address | uint32_t(call.tile + 1) : address) | call.dest_slice << 5;
  if (call.dest_slice) {
    sliced_resolves_ = true;
    ++stats_["resolves (3D slice)"];
  } else if (call.dest_width) {
    ++stats_["resolves (cube face, layer or mip level)"];
  }
  if (!depth) {
    // Copie flottante d'une ancienne profondeur, copie a la taille invitee d'un ancien resolve couleur.
    for (const uint32_t tag : {0x80000000u, 0x40000000u})
      if (auto stale = resolved_.find(image | tag); stale != resolved_.end()) {
        RetireResolved(stale->second);
        resolved_.erase(stale);
        ++texture_generation_;
      }
  }
  Texture& dest = resolved_[image];
  // Textures made of this image and others (ComposeResolved): the bindings memorized by fetch constant do not see its new contents.
  if (std::exchange(dest.in_composite, false)) ++texture_generation_;
  dest.pm4_guest_format = 0;
  // Du dernier dessin de la surface, pas de RB_COLOR_INFO a la copie : la resolution PM4 le remet en 8_8_8_8 (copie des octets tels
  // quels), alors que les dessins en 8_8_8_8_GAMMA ont laisse du lineaire dans l'image hote.
  if (dest.linear_stored != (!depth && source.linear_stored)) ++texture_generation_;  // le descripteur memorise en depend
  dest.linear_stored = !depth && source.linear_stored;
  if (!dest.texture || dest.format != format || dest.width != hostWidth || dest.height < hostHeight) {
    ++texture_generation_;
    if (dest.texture) RetireResolved(dest);
    dest.texture = device_->createTexture(RenderTextureDesc::ColorTarget(hostWidth, hostHeight, format));
    dest.format = format;
    dest.width = hostWidth;
    dest.height = hostHeight;
    RenderTextureViewDesc view;
    view.format = format;
    view.dimension = RenderTextureViewDimension::TEXTURE_2D;
    view.mipLevels = 1;
    dest.view = dest.texture->createTextureView(view);
    WriteSlot(1, dest.index, dest.texture.get(), dest.view.get());
  }

  // Draw the source into the destination with the resolve shader.
  Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
  SetTargets(dest.texture.get(), nullptr);
  const uint64_t key = uint64_t(format) | 1ull << 62;
  auto& pipeline = pipelines_[key];
  if (!pipeline) {
    RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = resolve_layout_.get();
    desc.vertexShader = resolve_vs_.get();
    desc.pixelShader = resolve_ps_.get();
    desc.renderTargetFormat[0] = format;
    desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
    desc.renderTargetCount = 1;
    pipeline = device_->createGraphicsPipeline(desc);
  }
  commands_->setGraphicsPipelineLayout(resolve_layout_.get());
  commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
  main_layout_bound_ = false;
  commands_->setPipeline(pipeline.get());
  commands_->setGraphicsPushConstants(0, &push);
  dest.scale = scale;
  dest.scale_x = scaleX;
  dest.serial = ++resolve_serial_;
  dest.pm4 = call.unscaled;
  dest.cover_w = dest.cover_h = dest.gpu_guest_format = 0;
  dest.fixed_bias = 0;
  // PM4 copy rewriting the whole image (no scale, channel swap or conversion beyond the destination format): what the memory copy it
  // stands for holds is derived from this image alone (GuestFromResolved, GuestPassFromResolved, or sampled as is: pm4_guest_format).
  if (call.unscaled && !depth && !crop && x == 0 && y == 0 && scale == 1.0f && scaleX == 1.0f && uint32_t(rect[2] - rect[0]) == width &&
      uint32_t(rect[3] - rect[1]) == height) {
    const bool swap_rb = (call.state.Reg(0x231B) >> 24) & 1;  // RB_COPY_DEST_INFO : composantes R et B echangees (copie A8R8G8B8 de D3D)
    // L'image porte deja le biais de la cible (g_ColorScale) : la memoire invitee = image * 2^copy_bias (ce qui reste a appliquer).
    const uint32_t number_type = (call.state.Reg(0x231B) >> 13) & 7;
    bool covers = false, direct = false;
    if (copy_bias == 0) {
      // k_8 copy of alpha (modes 12, 13): the image holds it in every component. Not covering, the fetch read the guest memory, never written.
      if ((push.mode == 12 || push.mode == 13) && number_type == 0) {
        covers = true;
      } else if (swap_rb) {
        // Le mode 3 du shader de resolution range la couleur dans l'ordre memoire d'une copie echangee : x = bleu.
        if (format == RenderFormat::R8G8B8A8_UNORM && destFormat == 6 && number_type == 0) covers = direct = true;  // k_8_8_8_8 (composite LDR, bloom de Trials Fusion)
        // k_5_6_5, same memory order (Trials Evolution: colour of the translucent shadow casters, which the sun light is multiplied by).
        if (format == RenderFormat::R8G8B8A8_UNORM && destFormat == 4 && number_type == 0) covers = true;
      } else if (format == RenderFormat::R16G16B16A16_FLOAT && destFormat == 32) covers = direct = true;  // k_16_16_16_16_FLOAT as is
      else if (format == RenderFormat::R16G16_UNORM && destFormat == 25 && number_type == 0) covers = direct = true;  // k_16_16 as is
      else if (format == RenderFormat::R16G16_FLOAT && (destFormat == 30 || destFormat == 31)) covers = direct = true;  // k_16_FLOAT / k_16_16_FLOAT as is (luminance de Trials Fusion)
      else if (format == RenderFormat::R8G8B8A8_UNORM && (destFormat == 61 || (destFormat == 2 && number_type == 0))) covers = true;
      else if (format == RenderFormat::R16G16B16A16_FLOAT && destFormat == 7 && number_type == 0) covers = true;  // k_2_10_10_10 (G-buffer)
    } else if (!swap_rb && format == RenderFormat::R16G16_FLOAT && destFormat == 25 && (number_type == 1 || number_type == 3) &&
               signed_k1616_.count(address & 0xFFFFF000)) {
      // Chaine de luminance de Trials Fusion : RB_COPY_DEST_INFO k_16_16 entier signe, biais +10 (octets bruts = valeur * 2^10). Flottant
      // de la cible garde, biais applique par ResolvedPass (fixed_bias).
      covers = true;
      dest.fixed_bias = copy_bias;
    }
    if (covers) {
      dest.cover_w = hostWidth;
      dest.cover_h = hostHeight;
      dest.gpu_guest_format = destFormat | (call.state.Reg(0x231B) & 3u) << 8;
      if (direct && !GpuResOff("direct")) dest.pm4_guest_format = dest.gpu_guest_format;
      // First slice of a taller image (below): the rows under it keep the other slices, which the game may not redraw every frame.
      if (partialH && dest.height >= destHeight) dest.cover_h = destHeight;
      // The textures built from this image (GetGuestTexture) change: the bindings memorized by fetch constant are to be redone, as
      // after the write-back of the copy (GuestMemoryWritten) that used to precede every reader.
      ++texture_generation_;
    }
  }
  RenderViewport viewport(float(x) * scaleX, float(y) * scale, float(rect[2] - rect[0]) * scaleX,
                          float(rect[3] - rect[1]) * scale);
  RenderRect scissor(int32_t(x * scaleX), int32_t(y * scale), int32_t((x + rect[2] - rect[0]) * scaleX),
                     int32_t((y + rect[3] - rect[1]) * scale));
  // The full-screen triangle covers the viewport; the shader reads by pixel.
  viewport = RenderViewport(0.0f, 0.0f, float(dest.width), float(dest.height));
  commands_->setViewports(&viewport, 1);
  commands_->setScissors(&scissor, 1);
  commands_->drawInstanced(3, 1, 0, 0);
  Transition(dest.texture.get(), RenderTextureLayout::SHADER_READ);
  ++stats_[depth ? "resolves (depth)" : "resolves (color)"];
  // PM4 copy of one slice of a taller image (Trials HD shadow atlas 512x1536: three 512x512 copies, the base moved one slice further and
  // the height reduced each time, as D3D does): written into the image of the first slice too, which the fetch of the whole texture reads.
  dest.partial_pitch = partialH ? destPitch : 0;
  dest.partial_height = partialH ? destHeight : 0;
  if (call.unscaled && !depth && !crop && x == 0 && y == 0 && scale == 1.0f && scaleX == 1.0f) {
    Texture* whole = nullptr;
    uint32_t rows = 0;
    for (auto& [base, other] : resolved_) {
      if (base >= image || (base & 0xFFF) || other.partial_pitch != destPitch || other.partial_height <= destHeight || other.format != format ||
          other.width != dest.width || (whole && other.partial_height <= whole->partial_height))
        continue;
      const uint32_t skipped = other.partial_height - destHeight;
      if (image - base != skipped * destPitch * ResolveDestBits(destFormat) / 8) continue;
      whole = &other;
      rows = skipped;
    }
    if (whole) {
      if (whole->height < whole->partial_height) {  // first time: the first slice comes back with the next frame
        RetireResolved(*whole);
        whole->texture = device_->createTexture(RenderTextureDesc::ColorTarget(whole->width, whole->partial_height, format));
        whole->height = whole->partial_height;
        RenderTextureViewDesc view;
        view.format = format;
        view.dimension = RenderTextureViewDimension::TEXTURE_2D;
        view.mipLevels = 1;
        whole->view = whole->texture->createTextureView(view);
        WriteSlot(1, whole->index, whole->texture.get(), whole->view.get());
      }
      const uint32_t copied = uint32_t(rect[3] - rect[1]);
      ResolvePushConstants slice = push;
      slice.offset_y -= int32_t(rows * (mean > 1.0f ? uint32_t(mean) : 1u));
      SetTargets(whole->texture.get(), nullptr);
      commands_->setGraphicsPushConstants(0, &slice);
      const RenderViewport wholeViewport(0.0f, 0.0f, float(whole->width), float(whole->height));
      const RenderRect wholeScissor(0, int32_t(rows), int32_t(rect[2] - rect[0]), int32_t(rows + copied));
      commands_->setViewports(&wholeViewport, 1);
      commands_->setScissors(&wholeScissor, 1);
      commands_->drawInstanced(3, 1, 0, 0);
      Transition(whole->texture.get(), RenderTextureLayout::SHADER_READ);
      whole->serial = ++resolve_serial_;
      if (whole->cover_h) whole->cover_h = std::max(whole->cover_h, rows + copied);
      ++texture_generation_;
      ++stats_["resolves (slice of a taller image)"];
    }
  }
  // Surface rendue a N x la taille invitee (Trials Fusion : profondeur 512x304 a l'echelle 2, entree de la pyramide Hi-Z) : la copie flottante est
  // faite a la taille invitee (mode 5 du shader de resolution : texel (pixel * N)), les offsets des fetchs du jeu etant en texels invites.
  // Avant : pas de copie, le fetch lisait la memoire invitee (jamais ecrite en retour) = zero = pyramide uniforme (tout au plan lointain).
  static const bool scaledDepthCopy = getenv("DASH_NGPU_NO_SCALED_DEPTHCOPY") == nullptr;
  const bool downscale = call.unscaled && scaledDepthCopy && scale == scaleX && scale > 1.0f && scale == std::floor(scale);
  // Jeux D3D : meme copie, a la taille et au rectangle de l'image empaquetee, des qu'un fetch 22 / 23 a ete vu (Kinect Adventures! : scene en
  // k_24_8_FLOAT, cartes d'ombre en k_24_8). Sans elle, .x = octet de stencil : rectangle d'ombre plein, particules et distorsion fausses.
  const bool d3dCopy = depth && !call.unscaled && !crop && depth_fetched_;
  if (d3dCopy || (depth && call.unscaled && !crop && x == 0 && y == 0 && ((scale == 1.0f && scaleX == 1.0f) || downscale))) {
    const uint32_t auxWidth = downscale ? width : hostWidth, auxHeight = downscale ? height : hostHeight;
    // Texture de profondeur lue par un fetch k_24_8 / k_24_8_FLOAT (22 / 23) : sur Xenos la profondeur en flottant dans .x. Copie R32_FLOAT
    // a part (le paquet D24S8 en RGBA8 ci-dessus sert les fetchs 8_8_8_8), cle adresse | 0x80000000, servie par DepthFetch.
    Texture& aux = resolved_[image | 0x80000000u];
    if (std::exchange(aux.in_composite, false)) ++texture_generation_;
    aux.pm4_guest_format = 0;
    if (!aux.texture || aux.width != auxWidth || aux.height < auxHeight) {
      ++texture_generation_;
      if (aux.texture) RetireResolved(aux);
      aux.texture = device_->createTexture(RenderTextureDesc::ColorTarget(auxWidth, auxHeight, RenderFormat::R32_FLOAT));
      aux.format = RenderFormat::R32_FLOAT;
      aux.width = auxWidth;
      aux.height = auxHeight;
      RenderTextureViewDesc view;
      view.format = RenderFormat::R32_FLOAT;
      view.dimension = RenderTextureViewDimension::TEXTURE_2D;
      view.mipLevels = 1;
      aux.view = aux.texture->createTextureView(view);
      WriteSlot(1, aux.index, aux.texture.get(), aux.view.get());
    }
    Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
    SetTargets(aux.texture.get(), nullptr);
    const uint64_t auxKey = uint64_t(RenderFormat::R32_FLOAT) | 1ull << 62;
    auto& auxPipeline = pipelines_[auxKey];
    if (!auxPipeline) {
      RenderGraphicsPipelineDesc desc;
      desc.pipelineLayout = resolve_layout_.get();
      desc.vertexShader = resolve_vs_.get();
      desc.pixelShader = resolve_ps_.get();
      desc.renderTargetFormat[0] = RenderFormat::R32_FLOAT;
      desc.renderTargetBlend[0] = RenderBlendDesc::Copy();
      desc.renderTargetCount = 1;
      auxPipeline = device_->createGraphicsPipeline(desc);
    }
    ResolvePushConstants auxPush{source.index, downscale ? 5u : 0u, downscale ? scale : 1.0f, int32_t(rect[0]), int32_t(rect[1]), 0};
    if (d3dCopy) auxPush.offset_x = push.offset_x, auxPush.offset_y = push.offset_y;
    commands_->setGraphicsPipelineLayout(resolve_layout_.get());
    commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
    main_layout_bound_ = false;
    commands_->setPipeline(auxPipeline.get());
    commands_->setGraphicsPushConstants(0, &auxPush);
    aux.scale = downscale ? 1.0f : scale;
    aux.scale_x = downscale ? 1.0f : scaleX;
    aux.serial = ++resolve_serial_;
    aux.pm4 = call.unscaled;
    aux.cover_w = aux.cover_h = aux.gpu_guest_format = 0;
    RenderViewport auxViewport(0.0f, 0.0f, float(aux.width), float(aux.height));
    const RenderRect auxScissor = d3dCopy ? scissor : RenderRect(0, 0, int32_t(rect[2] - rect[0]), int32_t(rect[3] - rect[1]));
    commands_->setViewports(&auxViewport, 1);
    commands_->setScissors(&auxScissor, 1);
    commands_->drawInstanced(3, 1, 0, 0);
    Transition(aux.texture.get(), RenderTextureLayout::SHADER_READ);
    ++stats_["resolves (depth, float copy)"];
  }
  // Resolve couleur d'une surface rendue a N x la taille invitee (Trials Fusion : HDR 512x304 invite en 1024x608 hote, resolve k_16_16_16_16_FLOAT
// relu en k_16_16_16_16_EXPAND par le bloom et la luminance avec des coordonnees en texels invites : ImageQuerySize doit rendre 512x304, et la
// valeur est la moyenne des N x N echantillons) : copie moyennee a la taille invitee, cle adresse | 0x40000000, servie a la place de l'image
// hote par la liaison des textures (DirectUsable sur la copie). DASH_NGPU_NO_SCALED_COLORCOPY=1 = ancien comportement (memoire invitee).
  static const bool scaledColorCopy = getenv("DASH_NGPU_NO_SCALED_COLORCOPY") == nullptr;
  if (scaledColorCopy && !depth && call.unscaled && !crop && x == 0 && y == 0 && scale == scaleX && scale > 1.0f && scale == std::floor(scale) &&
      format == RenderFormat::R16G16B16A16_FLOAT && destFormat == 32 && !((call.state.Reg(0x231B) >> 24) & 1) && ((call.state.Reg(0x231B) >> 13) & 7) == 7 &&
      (int32_t(call.state.Reg(0x231B) << 10) >> 26) == 0 && uint32_t(rect[2] - rect[0]) == width && uint32_t(rect[3] - rect[1]) == height) {
    Texture& aux = resolved_[image | 0x40000000u];
    if (!aux.texture || aux.format != format || aux.width != width || aux.height < height) {
      ++texture_generation_;
      if (aux.texture) RetireResolved(aux);
      aux.texture = device_->createTexture(RenderTextureDesc::ColorTarget(width, height, format));
      aux.format = format;
      aux.width = width;
      aux.height = height;
      RenderTextureViewDesc view;
      view.format = format;
      view.dimension = RenderTextureViewDimension::TEXTURE_2D;
      view.mipLevels = 1;
      aux.view = aux.texture->createTextureView(view);
      WriteSlot(1, aux.index, aux.texture.get(), aux.view.get());
    }
    Transition(source.texture.get(), RenderTextureLayout::SHADER_READ);
    SetTargets(aux.texture.get(), nullptr);
    auto& auxPipeline = pipelines_[uint64_t(format) | 1ull << 62];
    ResolvePushConstants auxPush{source.index, 6u, scale, int32_t(rect[0]), int32_t(rect[1]), 0};
    commands_->setGraphicsPipelineLayout(resolve_layout_.get());
    commands_->setGraphicsDescriptorSet(texture_2d_set_.get(), 0);
    main_layout_bound_ = false;
    commands_->setPipeline(auxPipeline.get());
    commands_->setGraphicsPushConstants(0, &auxPush);
    aux.scale = aux.scale_x = 1.0f;
    aux.serial = ++resolve_serial_;
    aux.pm4 = true;
    aux.cover_w = width;
    aux.cover_h = height;
    aux.gpu_guest_format = destFormat | (call.state.Reg(0x231B) & 3u) << 8;
    aux.pm4_guest_format = aux.gpu_guest_format;
    RenderViewport auxViewport(0.0f, 0.0f, float(width), float(height));
    RenderRect auxScissor(0, 0, int32_t(width), int32_t(height));
    commands_->setViewports(&auxViewport, 1);
    commands_->setScissors(&auxScissor, 1);
    commands_->drawInstanced(3, 1, 0, 0);
    Transition(aux.texture.get(), RenderTextureLayout::SHADER_READ);
    ++texture_generation_;
    ++stats_["resolves (color, copy at guest size)"];
  }
  if (static const bool sync_resolves = getenv("DASH_NGPU_RESOLVE_SYNC") != nullptr; sync_resolves) SubmitAndWait();  // diagnostic : attente GPU apres chaque resolution
  if (dump_frame_ == frame_number_) {  // DASH_NGPU_RESOLVEDUMP_DIR : chaque resolution de l'image, en PPM 8 bits (flottants satures a 0..1)
    std::vector<uint8_t> data;
    uint32_t w = 0, h = 0, bpp = 0;
    RenderFormat fmt = RenderFormat::UNKNOWN;
    float sx = 1, sy = 1;
    if (ReadResolvedNow(address, data, w, h, fmt, bpp, sx, sy, image & 0xFFF)) {
      auto half = [](uint16_t v) {
        const uint32_t e = (v >> 10) & 31, m = v & 1023;
        float f = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? 65504.0f : std::ldexp(float(m | 1024), int(e) - 25);
        return (v & 0x8000) ? -f : f;
      };
      auto to8 = [](float f) { return uint8_t(std::lround(std::min(1.0f, std::max(0.0f, f)) * 255.0f)); };
      char name[512];
      std::snprintf(name, sizeof name, "%s/r%02u_%08X_%ux%u_fmt%u.ppm", std::getenv("DASH_NGPU_RESOLVEDUMP_DIR") ? std::getenv("DASH_NGPU_RESOLVEDUMP_DIR") : ".",
                    dump_serial_++, address, w, h, unsigned(fmt));
      if (static const bool raw = getenv("DASH_NGPU_RESOLVEDUMP_RAW") != nullptr; raw) {   // octets hote bruts (flottants non satures) : <nom>.raw, entete dans le nom
        std::string rawName = std::string(name) + ".raw." + std::to_string(w) + "x" + std::to_string(h) + "x" + std::to_string(bpp) + "f" + std::to_string(unsigned(fmt));
        if (FILE* f = std::fopen(rawName.c_str(), "wb")) { std::fwrite(data.data(), 1, data.size(), f); std::fclose(f); }
      }
      if (FILE* f = std::fopen(name, "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        double sum = 0;
        std::vector<uint8_t> row(size_t(w) * 3);
        for (uint32_t yy = 0; yy < h; ++yy) {
          for (uint32_t xx = 0; xx < w; ++xx) {
            const uint8_t* px = data.data() + (size_t(yy) * w + xx) * bpp;
            float c[3] = {0, 0, 0};
            if (fmt == RenderFormat::R16G16B16A16_FLOAT) for (int k = 0; k < 3; ++k) c[k] = half(uint16_t(px[2 * k] | px[2 * k + 1] << 8));
            else if (fmt == RenderFormat::R16G16_FLOAT) for (int k = 0; k < 2; ++k) c[k] = half(uint16_t(px[2 * k] | px[2 * k + 1] << 8));
            else if (fmt == RenderFormat::R16_FLOAT) c[0] = c[1] = c[2] = half(uint16_t(px[0] | px[1] << 8));
            else if (fmt == RenderFormat::R16G16_UNORM) for (int k = 0; k < 2; ++k) c[k] = float(px[2 * k] | px[2 * k + 1] << 8) / 65535.0f;
            else if (fmt == RenderFormat::R8G8B8A8_UNORM || fmt == RenderFormat::B8G8R8A8_UNORM) for (int k = 0; k < 3; ++k) c[k] = px[k] / 255.0f;
            else if (bpp >= 1) c[0] = c[1] = c[2] = px[0] / 255.0f;
            for (int k = 0; k < 3; ++k) { row[xx * 3 + k] = to8(c[k]); sum += c[k]; }
          }
          std::fwrite(row.data(), 1, row.size(), f);
        }
        std::fclose(f);
        std::fprintf(stderr, "[resolvedump] %s moyenne %.4f\n", name, sum / (3.0 * w * h));
      }
    }
  }

  // The guest memory this resolve stands for, watched from now on: once the game writes it again (the avatar editor reuses the memory of
  // a thumbnail for a glyph atlas), the fetches read the guest copy. Tiled destinations cover whole 32x32 tiles.
  dest.resolved_size = ((width + 31) & ~31u) * ((height + 31) & ~31u) * ResolveDestBits(destFormat) / 8;
  if (call.dest_group_bytes) dest.resolved_size = call.dest_group_bytes;
  if (watcher_) dest.watch_stamp = watcher_->Watch(address & 0x1FFFFFFF, dest.resolved_size);

  // Clears that ride on the resolve, limited to the resolved rect (with
  // predicated tiling that is the tile; the other bands are still to resolve).
  if (call.flags & 0x300) {
    ClearCall clear;
    clear.state = call.state;
    clear.has_rect = true;
    std::copy(rect, rect + 4, clear.rect);
    clear.flags = ((call.flags & 0x100) ? 0x1 : 0) | ((call.flags & 0x200) ? 0x10 : 0);
    const uint32_t color = call.state.Reg(0x231E);  // RB_COLOR_CLEAR (8_8_8_8)
    for (int c = 0; c < 4; ++c) clear.color[c] = float((color >> (8 * c)) & 0xFF) / 255.0f;
    clear.depth = call.clear_depth;
    clear.flags |= (call.flags & 0x200) ? 0x20 : 0;
    // PM4 copy (no D3D argument): the clear values are those of the registers, raw EDRAM words. A reverse-Z surface is
    // cleared to 0, not 1 (Trials Evolution: the spot shadow maps drawn after such a copy stayed empty).
    if (call.unscaled) PackedClearValues(call.state, call.color_target, clear);
    clear.color_target = call.color_target;
    clear.unscaled = call.unscaled;
    if (call.tiled) pending_clears_.emplace_back(clear, std::vector<uint8_t>(clear.state.data, clear.state.data + xenos::kCanonicalStateSize));
    else Clear(clear);
  }
}

void Renderer::FlushClears() {
  for (auto& [clear, state] : std::exchange(pending_clears_, {})) {
    clear.state.data = state.data();
    Clear(clear);
  }
}

struct Renderer::ExportSwap {
  VkDevice device = VK_NULL_HANDLE;
  VkShaderModule module = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  bool tried = false;
  // Un tampon par image en vol, alloue dans l'ordre et repris quand l'image ressert.
  static constexpr uint64_t kSize = 32u << 20;
  std::array<std::unique_ptr<RenderBuffer>, kFramesInFlight> buffers;
  uint64_t used = 0, used_frame = ~0ull;
  struct Params {   // constantes d'export_swap.comp
    uint64_t source, target;
    uint32_t count, endian, stride, opCount, limit, ops[16];
  };
  // (source, octets, endian, stride, conversions) -> copie, tant que les fenetres ne changent pas.
  std::map<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t, std::vector<uint32_t>>, Swapped> done;
  ~ExportSwap() {
    if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    if (module) vkDestroyShaderModule(device, module, nullptr);
  }
};

void Renderer::Draw(const DrawCall& call) {
  ++draws_requested_;
  FlushClears();
  if (profile_.split_draws && ++draws_since_submit_ > profile_.split_draws) SubmitPart();
  GpuProfScope gpuprof(this, (call.vs_key & 0x7FFFFFFF) << 32 | uint32_t(call.ps_key));
  if (unscaled_ != call.honor_vte) last_color_ = last_depth_ = nullptr;
  keep_edram_color_ = call.keep_edram_color;
  unscaled_ = call.honor_vte;  // frontal PM4 : surfaces sans echelle de scene
  msaa_grid_ = call.honor_vte;
  const xenos::DeviceState& state = call.state;
  export_retry_ = false;
  if (!export_live_.empty() && call.indices_size && !call.inline_indices && ExportOverlaps(call.indices_address, call.indices_size)) {
    export_retry_ = true;   // indices exportes : lus ici par le processeur
    return;
  }
  // BeginConditionalSurvey(id, 1) : le GPU compte ce qui passe le test de profondeur puis tue les pixels, rien ne s'ecrit (Trials HD : un quad par
  // lampe, sinon carre noir dans l'albedo).
  if ((state.Reg(xenos::reg::PA_SC_VIZ_QUERY) & 0x81) == 0x81) return;
  // Diagnostic : DASH_NGPU_HIDE_FILE=<fichier> : 32 bits de poids faible (hexa, separes par des blancs) des cles de VS ou de PS non dessines, relu a
  // chaque image. Jeu en pause : isole un dessin par dichotomie.
  if (static const char* hide = getenv("DASH_NGPU_HIDE_FILE"); hide) {
    static thread_local uint64_t read_at = ~0ull;  // scene et NUI dessinent chacune sur leur fil
    static thread_local std::vector<uint32_t> hidden;
    if (read_at != frame_number_) {
      read_at = frame_number_;
      hidden.clear();
      if (FILE* f = fopen(hide, "r")) {
        for (unsigned v; fscanf(f, "%x", &v) == 1;) hidden.push_back(v);
        fclose(f);
      }
    }
    for (const uint32_t v : hidden)
      if (uint32_t(call.vs_key) == v || uint32_t(call.ps_key) == v) return;
  }
  // Diagnostic : ne garde de la passe G-buffer de Trials Fusion (couleur 0 a la base EDRAM 0x1EE, pas 1040, triangles) que les dessins
  // dont le vertex shader (32 bits de poids faible de la cle) vaut DASH_NGPU_ONLYVS (hexadecimal).
  if (static const char* only = getenv("DASH_NGPU_ONLYVS"); only && call.honor_vte && call.primitive == 4 &&
      (state.Reg(xenos::reg::RB_COLOR_INFO) & 0xFFF) == 0x1EE && (state.Reg(xenos::reg::RB_SURFACE_INFO) & 0x3FFF) == 0x410 &&
      uint32_t(call.vs_key) != uint32_t(strtoul(only, nullptr, 16)))
    return;
  // Diagnostic : DASH_NGPU_REQSKIP_FILE=<fichier> : liste hexadecimale (virgules) de VS (32 bits de poids faible) non dessines dans la passe de requetes VT (surface 04000140, couleur 0x20)
  if (static const char* rf = getenv("DASH_NGPU_REQSKIP_FILE"); rf && state.Reg(xenos::reg::RB_SURFACE_INFO) == 0x04000140u &&
      (state.Reg(xenos::reg::RB_COLOR_INFO) & 0xFFF) == 0x20) {
    if (FILE* f = fopen(rf, "r")) {
      char buf[512] = {};
      size_t n = fread(buf, 1, sizeof buf - 1, f);
      fclose(f);
      buf[n] = 0;
      for (const char* q = buf; *q;) {
        char* e = nullptr;
        uint32_t v = uint32_t(strtoul(q, &e, 16));
        if (e == q) break;
        if (uint32_t(call.vs_key) == v) return;
        q = *e == ',' ? e + 1 : e;
        if (!*e) break;
      }
    }
  }
  // Diagnostic : DASH_NGPU_REQCOUNT_FILE=<fichier "min max [seul]"> : dans la passe de requetes VT, les dessins de F6708141 dont le nombre d'indices
  // sort de [min, max] sont ignores ; avec seul=1, tout autre dessin de la passe l'est aussi.
  if (static const char* cf = getenv("DASH_NGPU_REQCOUNT_FILE"); cf && state.Reg(xenos::reg::RB_SURFACE_INFO) == 0x04000140u &&
      (state.Reg(xenos::reg::RB_COLOR_INFO) & 0xFFF) == 0x20) {
    unsigned lo = 0, hi = ~0u, only = 0;
    if (FILE* f = fopen(cf, "r")) {
      if (fscanf(f, "%u %u %u", &lo, &hi, &only) < 2) { lo = 0; hi = ~0u; only = 0; }
      fclose(f);
    }
    if (uint32_t(call.vs_key) == 0xF6708141u ? (call.count < lo || call.count > hi) : only != 0) return;
  }
  // Diagnostic : DASH_NGPU_SKIPVS=h1,h2,... ne dessine pas (passe G-buffer, toutes primitives) les VS dont les 32 bits de poids faible de la cle valent h.
  if (static const char* skip = getenv("DASH_NGPU_SKIPVS"); skip && (state.Reg(xenos::reg::RB_COLOR_INFO) & 0xFFF) == 0x1EE &&
      (state.Reg(xenos::reg::RB_SURFACE_INFO) & 0x3FFF) == 0x410) {
    for (const char* q = skip; *q;) {
      char* e = nullptr;
      uint32_t v = uint32_t(strtoul(q, &e, 16));
      if (uint32_t(call.vs_key) == v) return;
      if (e == q) break;
      q = *e == ',' ? e + 1 : e;
      if (!*e) break;
    }
  }
  RenderPrimitiveTopology topology;
  bool quads = false;
  bool rects = false;
  bool lineLoop = false;
  // PA_SU_SC_MODE_CNTL bit 21: the index VGT_MULTI_PRIM_IB_RESET_INDX starts a new strip, fan or loop.
  const bool resets = call.indices_size && ((state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL) >> 21) & 1);
  // Fans are not restarted by the pipeline (plume: strips only): cut into triangles below.
  const bool cutFans = resets && (call.primitive == 5 || call.primitive == 15);
  // VGT_OUTPUT_PATH_CNTL: tessellation, not done. Counted only: it applies in the explicit major mode, and games leave the register set.
  if ((state.Reg(0x2284) & 3) == 1) ++stats_["draw with the tessellation path set, primitive " + std::to_string(call.primitive)];
  switch (call.primitive) {
    case 1: topology = RenderPrimitiveTopology::POINT_LIST; break;
    case 2: topology = RenderPrimitiveTopology::LINE_LIST; break;
    case 3: topology = RenderPrimitiveTopology::LINE_STRIP; break;
    case 4: case 7: topology = RenderPrimitiveTopology::TRIANGLE_LIST; break;  // 7: a triangle list too, with W flags
    case 5: topology = cutFans ? RenderPrimitiveTopology::TRIANGLE_LIST : RenderPrimitiveTopology::TRIANGLE_FAN; break;
    case 6: topology = RenderPrimitiveTopology::TRIANGLE_STRIP; break;
    case 8:  // rectangle list: 3 vertices per rectangle, the 4th (v1 + v2 - v0) is built below
      topology = RenderPrimitiveTopology::TRIANGLE_LIST;
      rects = true;
      break;
    case 13:  // quad list: expanded to triangles below
      topology = RenderPrimitiveTopology::TRIANGLE_LIST;
      quads = true;
      break;
    case 12:  // line loop: the closing index is appended below
      topology = RenderPrimitiveTopology::LINE_STRIP;
      lineLoop = true;
      break;
    case 14: topology = RenderPrimitiveTopology::TRIANGLE_STRIP; break;  // quad strip: the same triangles
    case 15: topology = cutFans ? RenderPrimitiveTopology::TRIANGLE_LIST : RenderPrimitiveTopology::TRIANGLE_FAN; break;  // polygon
    case 0x15: topology = RenderPrimitiveTopology::LINE_STRIP; break;      // 2D line strip
    case 0x16: topology = RenderPrimitiveTopology::TRIANGLE_STRIP; break;  // 2D triangle strip
    default:
      ++stats_["draw skipped: primitive " + std::to_string(call.primitive)];
      return;
  }
  // Indices invites (gros-boutistes) du dessin, pour les developpements faits sur l'hote.
  const auto guestIndices = [&]() {
    const uint32_t width = call.indices_32bit ? 4 : 2;
    const uint8_t* source = call.inline_indices ? call.inline_indices : physical_ + (call.indices_address & 0x1FFFFFFF);
    const uint64_t first = uint64_t(call.start) * width;
    const uint32_t available = call.indices_size > first ? uint32_t((call.indices_size - first) / width) : 0;
    std::vector<uint32_t> indices(std::min(call.count, available));
    for (size_t i = 0; i < indices.size(); ++i) {
      const uint8_t* p = source + first + i * width;
      indices[i] = width == 4 ? xenos::LoadBE32(p) : uint32_t(p[0]) << 8 | p[1];
    }
    return indices;
  };
  // Liste de rectangles indexee : les sommets sont rassembles par index avant d'ajouter le quatrieme.
  const bool indexedRects = rects && call.indices_size;
  std::vector<uint32_t> rectIndices;
  if (indexedRects) {
    rectIndices = guestIndices();
    for (uint32_t& index : rectIndices) index += call.base_vertex;
    ++stats_["draws (indexed rectangle list)"];
  }
  const uint32_t rectTotal = std::min<uint32_t>((indexedRects ? uint32_t(rectIndices.size()) : call.count) / 3, 16383);
  Shader* vs = GetShader(call.vs_key);
  Shader* ps = call.ps_key ? GetShader(call.ps_key) : nullptr;  // ps_key 0 : sans pixel shader (profondeur / stencil seuls)
  if (!vs || (call.ps_key && !ps)) {
    ++stats_["draw skipped: shader not in cache"];
    // Once per missing key: the facade names the shaders it could not find when the game creates them, but a key the
    // renderer cannot turn into a shader (not in the cache, or a cache entry that failed to build) was silent.
    static std::set<uint64_t> reported;
    for (const auto& [missing, key, kind] : {std::tuple<bool, uint64_t, const char*>{!vs, call.vs_key, "vertex"},
                                              {call.ps_key && !ps, call.ps_key, "pixel"}}) {
      if (missing && reported.insert(key).second) {
        fprintf(stderr, "[ngpu] draw skipped: %s shader %016llX not available to the renderer\n", kind, (unsigned long long)key);
        char text[96];
        snprintf(text, sizeof(text), "draw skipped: %s shader %016llX not available to the renderer", kind, (unsigned long long)key);
        ++stats_[text];
      }
    }
    return;
  }

  // Vertex input from the patched vfetch instructions, decoded once for each
  // shader and set of fetches.
  // 16-bit elements per slot (byte offset, dwords): Xenos keeps the first
  // component in the high half of each dword, so after the 32-bit swap their
  // halves are put back in order.
  // (VertexLayout::half_swaps; narrowed holds the 32-bit integers fed to float
  // inputs per slot, byte offset and conversion, packed the 8_8_8_8 normals.)
  uint32_t lastStride = 0, lastSlot = 0;
  // What the GPU loads is the object's physical part as D3D patched it.
  static const bool traceSkips = getenv("NATIVE_GPU_TRACE_SKIPS") != nullptr;  // debugging
  const auto traceSkip = [&](const char* why) {
    if (traceSkips) {
      fprintf(stderr, "SKIP %s vs %016llX ps %016llX prim %u count %u\n", why, (unsigned long long)call.vs_key,
              (unsigned long long)call.ps_key, call.primitive, call.count);
    }
  };
  if (!call.vs_physical) {
    ++stats_["draw skipped: no vertex microcode"];
    return;
  }
  const uint8_t* microcode = call.vs_physical + vs->microcode_offset;
  const size_t microcodeSize = call.vs_physical_size - std::min<size_t>(call.vs_physical_size, vs->microcode_offset);
  size_t fetchesEnd = 0;
  for (const Shader::Element& element : vs->elements) fetchesEnd = std::max<size_t>(fetchesEnd, (element.address + 1) * 12);
  const uint64_t layoutKey = XXH3_64bits_withSeed(microcode, std::min(fetchesEnd, microcodeSize), rects ? ~call.vs_key : call.vs_key);  // NeedsWideVertex
  VertexLayout& vertexLayout = vertex_layouts_[layoutKey];
  const bool freshLayout = !vertexLayout.valid;
  if (freshLayout) vertexLayout = VertexLayout();
  std::vector<RenderInputElement>& inputElements = vertexLayout.elements;
  std::vector<RenderInputSlot>& inputSlots = vertexLayout.slots;
  std::vector<uint32_t>& slotFetch = vertexLayout.slot_fetch;
  auto& halfSwaps = vertexLayout.half_swaps;
  auto& rectFloats = vertexLayout.rect_floats;   // rectangle lists: float elements per slot, for the 4th vertex
  auto& narrowed = vertexLayout.narrowed;
  auto& wideElements = vertexLayout.wide;
  auto& guestStrides = vertexLayout.guest_strides;
  auto& packed = vertexLayout.packed;
  bool& packedNormals = vertexLayout.packed_normals;
  bool& halfNormals = vertexLayout.half_normals;
  bool& byteNormals = vertexLayout.byte_normals;
  // Conversion d'un mot du flux, une seule fois : plusieurs elements peuvent lire les memes octets (Unreal Engine 3 fait pointer les jeux
  // de coordonnees absents d'un maillage sur le dernier present ; deux echanges de demi-mots s'annulaient : U et V transposes).
  const auto convertOnce = [&](std::vector<std::pair<uint32_t, uint32_t>>& list, uint32_t offset, uint32_t value) {
    for (const auto& [at, present] : list) {
      if (at != offset) continue;
      if (present != value) ++stats_["vertex word read by two elements in different ways"];
      return;
    }
    list.emplace_back(offset, value);
  };
  if (freshLayout) for (const Shader::Element& element : vs->elements) {
    // D3D relinks the vertex fetches it loads: registers may move between
    // fetch instructions, and swizzles change (x and y swapped for its 16-bit
    // pairs). Use the fetch writing the element's original destination register
    // and components, among the elements' fetch slots.
    const auto written = [](uint32_t swizzle) {
      uint32_t mask = 0;
      for (uint32_t c = 0; c < 4; ++c) mask |= uint32_t(((swizzle >> (3 * c)) & 7) != 7) << c;
      return mask;
    };
    size_t at = element.address * 12;
    const auto matches = [&](size_t candidate) {
      if (candidate + 12 > microcodeSize) return false;
      const uint32_t word0 = xenos::LoadBE32(microcode + candidate);
      // A mini fetch keeps the index of the full one before it.
      const bool index = !element.indexed || (xenos::LoadBE32(microcode + candidate + 4) >> 30 & 1) ||
                         (((word0 >> 5) & 0x3F) | (word0 >> 30) << 6) == element.index_source;
      return (word0 & 0x1F) == 0 && ((word0 >> 12) & 0x3F) == element.dst_register && index &&
             written(xenos::LoadBE32(microcode + candidate + 4) & 0xFFF) == written(element.dst_swizzle);
    };
    // An indexed fetch is read in place unless D3D moved it: its rows share destination registers with other bones'.
    const bool inPlace = element.indexed && at + 12 <= microcodeSize && ((xenos::LoadBE32(microcode + at) >> 12) & 0x3F) == element.dst_register;
    if (!inPlace) for (const Shader::Element& other : vs->elements) {
      if (matches(other.address * 12)) {
        at = other.address * 12;
        break;
      }
    }
    if (at + 12 > microcodeSize) {
      ++stats_["draw skipped: vertex fetch outside microcode"];
      return;
    }
    xenos::VertexFetchInstruction fetch = xenos::DecodeVertexFetchInstruction(microcode + at);
    if (static const bool vfLog = getenv("DASH_NGPU_VFLOG") != nullptr; vfLog)  // debugging: vertex elements of each new layout
      fprintf(stderr, "[vflog-layout vs %016llX] usage %u.%u indexed %d at %zu slot %u fmt %u stride %u off %d exp %d signed %d int %d mini %d dstreg %u swz conteneur %03X execution %03X\n",
              (unsigned long long)call.vs_key, element.usage, element.usage_index, element.indexed ? 1 : 0, at / 12, fetch.fetch_slot, fetch.format,
              fetch.stride, fetch.offset, fetch.exp_adjust, fetch.is_signed, fetch.is_integer, fetch.is_mini, element.dst_register, unsigned(element.dst_swizzle),
              unsigned(xenos::LoadBE32(microcode + at + 4) & 0xFFF));
    if (!fetch.is_vfetch) {
      ++stats_["draw skipped: vertex element is not a vfetch"];
      traceSkip("notvfetch");
      return;
    }
    if (fetch.is_mini) {
      // A mini fetch takes the stride and slot of the full fetch before it
      // in the microcode.
      fetch.stride = lastStride;
      fetch.fetch_slot = lastSlot;
      for (size_t back = at; back >= 12;) {
        back -= 12;
        const xenos::VertexFetchInstruction full = xenos::DecodeVertexFetchInstruction(microcode + back);
        if (full.is_vfetch && !full.is_mini) {
          fetch.stride = full.stride;
          fetch.fetch_slot = full.fetch_slot;
          break;
        }
      }
    } else {
      lastStride = fetch.stride;
      lastSlot = fetch.fetch_slot;
    }
    // The container's swizzle picks among the input's components: give each the one the patched fetch writes there.
    const auto componentChoice = [&](const char* conflict) {
      const uint32_t patched = xenos::LoadBE32(microcode + at + 4) & 0xFFF;
      uint32_t choice = ngpu_core::vertex_convert::kIdentityChoice, chosen = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t r = (patched >> (3 * i)) & 7, c = (element.dst_swizzle >> (3 * i)) & 7;
        if (c > 3 || r > 5) continue;
        if ((chosen >> c & 1) && ((choice >> (3 * c)) & 7) != r) ++stats_[conflict];
        chosen |= 1u << c;
        choice = (choice & ~(7u << (3 * c))) | r << (3 * c);
      }
      return choice;
    };
    if (element.indexed) {
      // Read by the shader from memory (xeIndexedVertexFetch): not a vertex input.
      if (((xenos::LoadBE32(microcode + at) >> 12) & 0x3F) != element.dst_register) {
        ++stats_["indexed vertex fetch: patched destination differs"];
      }
      const uint32_t rank = uint32_t(&element - vs->elements.data());
      if (rank < 32) {
        const uint32_t choice = componentChoice("indexed vertex fetch: component read two ways");
        vertexLayout.indexed.push_back({rank, fetch.fetch_slot, fetch.stride, fetch.format, fetch.offset,
                                        uint32_t(fetch.is_signed) | uint32_t(fetch.is_integer) << 1 |
                                            (uint32_t(fetch.exp_adjust) & 0x3F) << 2 | choice << 8});
      } else {
        ++stats_["indexed vertex fetch: more than 32 elements"];
      }
      continue;
    }
    // A fetch of constants only (0 and 1 in its swizzle, no vertex data): vertices
    // without this attribute, such as the wires' normals. Left unbound, it reads 0.
    bool fetchesData = false;
    for (uint32_t c = 0; c < 4; ++c) {
      fetchesData |= ((xenos::LoadBE32(microcode + at + 4) >> (3 * c)) & 7) < 4;
    }
    if (!fetchesData) continue;
    const bool raw = IsRawUsage(element.usage);
    // Octets entiers 0..255 (num_format 1) : le shader fait lui-meme * 1/127.5 - 1 (Unreal Engine 3), composante w comprise (signe de la binormale).
    // Ramenes a 0..1 comme les fractions, toutes les normales valaient (-1 -1 -1).
    const bool bytes = raw && fetch.format == xenos::k_8_8_8_8 && fetch.is_integer && !fetch.is_signed;
    const bool wide = !raw && NeedsWideVertex(fetch, element.usage, rects);
    if (raw && fetch.exp_adjust) {  // normals are packed as 10_11_11 fractions
      ++stats_["vertex exp_adjust " + std::to_string(fetch.exp_adjust) + " ignored: usage " + std::to_string(element.usage) + "." +
               std::to_string(element.usage_index) + " format " + std::to_string(fetch.format)];
    }
    const RenderFormat format = wide ? (element.usage == 2 ? RenderFormat::R32G32B32A32_UINT : RenderFormat::R32G32B32A32_FLOAT)
                                : bytes ? RenderFormat::R8G8B8A8_UINT : raw ? RawVertexFormat(fetch.format) : VertexFormat(fetch, element.usage);
    // Normales d'un autre format : reecrites en 10_11_11 (valeurs normalisees).
    const bool repacked = raw && !bytes && (fetch.format == xenos::k_8_8_8_8 || fetch.format == xenos::k_2_10_10_10 ||
                                            fetch.format == xenos::k_11_11_10 || fetch.format == xenos::k_16_16 || fetch.format == xenos::k_16_16_16_16);
    if (bytes) byteNormals = true;
    else if (repacked || (raw && fetch.format == xenos::k_10_11_11)) packedNormals = true;
    if (raw && (fetch.format == xenos::k_16_16_FLOAT || fetch.format == xenos::k_16_16_16_16_FLOAT)) {
      halfNormals = true;
    }
    const int32_t location = UsageLocation(element.usage, element.usage_index);
    if (format == RenderFormat::UNKNOWN || location < 0) {
      ++stats_[(location < 0 ? "vertex element without a location: usage " : "vertex element format: usage ") +
               std::to_string(element.usage) + "." + std::to_string(element.usage_index) + " format " +
               std::to_string(fetch.format) + (fetch.is_signed ? " signed" : "") +
               (fetch.is_integer ? " integer" : "")];
      continue;
    }
    uint32_t slot = 0;
    while (slot < slotFetch.size() && (slotFetch[slot] != fetch.fetch_slot || wideElements[slot].empty() == wide)) ++slot;
    if (slot == slotFetch.size()) {
      slotFetch.push_back(fetch.fetch_slot);
      guestStrides.push_back(fetch.stride * 4);
      inputSlots.emplace_back(slot, wide ? 0 : fetch.stride * 4);
      halfSwaps.emplace_back();
      rectFloats.emplace_back();
      narrowed.emplace_back();
      packed.emplace_back();
      wideElements.emplace_back();
    }
    if (wide) {
      const uint32_t rank = uint32_t(wideElements[slot].size());
      wideElements[slot].emplace_back(uint32_t(fetch.offset * 4), ngpu_core::vertex_convert::PackConversion(
                                          fetch, element.usage == 2, componentChoice("wide vertex fetch: component read two ways")));
      if (guestStrides[slot]) inputSlots[slot].stride = (rank + 1) * 16;
      if (element.usage != 2) rectFloats[slot].emplace_back(rank * 16, 4);
      inputElements.emplace_back("", 0, uint32_t(location), format, slot, rank * 16);
      ++stats_["vertex elements widened: format " + std::to_string(fetch.format)];
      continue;
    }
    if (repacked) {
      // bit 0 : signe ; bits 1.. : format source
      convertOnce(packed[slot], uint32_t(fetch.offset * 4), uint32_t(fetch.is_signed) | fetch.format << 1);
    }
    // narrowed : signe | entier << 1 | format << 2 | exposant << 8 (6 bits), un mot par entree.
    const uint32_t conversion = uint32_t(fetch.is_signed) | uint32_t(fetch.is_integer) << 1 | fetch.format << 2 | (uint32_t(fetch.exp_adjust) & 0x3F) << 8;
    const uint32_t intWords = raw || element.usage == 2              ? 0
                              : fetch.format == xenos::k_32          ? 1
                              : fetch.format == xenos::k_32_32       ? 2
                              : fetch.format == xenos::k_32_32_32_32 ? 4
                                                                     : 0;
    for (uint32_t d = 0; d < intWords; ++d) convertOnce(narrowed[slot], uint32_t((fetch.offset + int32_t(d)) * 4), conversion);
    if (intWords) rectFloats[slot].emplace_back(uint32_t(fetch.offset * 4), intWords);
    if (!raw) {
      const uint32_t components = fetch.format == xenos::k_32_FLOAT           ? 1
                                  : fetch.format == xenos::k_32_32_FLOAT      ? 2
                                  : fetch.format == xenos::k_32_32_32_FLOAT   ? 3
                                  : fetch.format == xenos::k_32_32_32_32_FLOAT ? 4
                                                                              : 0;
      if (components) rectFloats[slot].emplace_back(uint32_t(fetch.offset * 4), components);
    }
    if (static const bool swizzleFix = [] { const char* e = getenv("DASH_NGPU_NOVTXSWZ"); return !(e && e[0] == '1'); }(); swizzleFix && (!raw || bytes) &&
        fetch.format == xenos::k_8_8_8_8 && !element.indexed) {
      const uint32_t runtimeSwizzle = xenos::LoadBE32(microcode + at + 4) & 0xFFF, containerSwizzle = uint32_t(element.dst_swizzle) & 0xFFF;
      uint32_t source[4] = {7, 7, 7, 7};
      bool valid = runtimeSwizzle != containerSwizzle, changed = false;
      for (uint32_t i = 0; i < 4 && valid; ++i) {
        const uint32_t r = (runtimeSwizzle >> (3 * i)) & 7, c = (containerSwizzle >> (3 * i)) & 7;
        if (r > 3 || c > 3) continue;   // constante 0/1 ou composante non ecrite : rien a permuter
        if (source[c] != 7) valid = false; else source[c] = r;
        changed |= r != c;
      }
      if (valid && changed)
        convertOnce(halfSwaps[slot], uint32_t(fetch.offset * 4), kComponentPermutation | source[0] | source[1] << 3 | source[2] << 6 | source[3] << 9);
    }
    if (repacked) {
      // demi-mots deja lus dans l'ordre par la reecriture
    } else if (fetch.format == xenos::k_16_16 || fetch.format == xenos::k_16_16_FLOAT) {
      convertOnce(halfSwaps[slot], uint32_t(fetch.offset * 4), 1);
    } else if (fetch.format == xenos::k_16_16_16_16 || fetch.format == xenos::k_16_16_16_16_FLOAT) {
      convertOnce(halfSwaps[slot], uint32_t(fetch.offset * 4), 1);   // un mot a la fois : un autre element peut n'en lire qu'un
      convertOnce(halfSwaps[slot], uint32_t(fetch.offset * 4 + 4), 1);
    }
    if (static const char* vk = getenv("DASH_NGPU_VTXLOG"); vk && call.vs_key == strtoull(vk, nullptr, 16)) {  // diagnostic : format et premiers sommets d'un VS (cle hexa)
      static int logged = 0;
      if (logged++ < 40) {
        const xenos::VertexFetch vf = xenos::DecodeVertexFetch(state, fetch.fetch_slot);
        fprintf(stderr, "[vtxlog f%llu] usage %u.%u fmt %u signed %d integer %d offset %u stride %u slot %u addr %08X size %u endian %u count %u :", (unsigned long long)frame_number_,
                element.usage, element.usage_index, fetch.format, fetch.is_signed, fetch.is_integer, fetch.offset, fetch.stride, fetch.fetch_slot, vf.address, vf.size, vf.endian, call.count);
        for (uint32_t i = 0; i < 6 && vf.size; ++i) fprintf(stderr, " %08X", xenos::LoadBE32(physical_ + (vf.address & 0x1FFFFFFF) + size_t(i) * std::max(fetch.stride, 1u) * 4 + fetch.offset * 4));
        fputc('\n', stderr);
      }
    }
    inputElements.emplace_back("", 0, uint32_t(location), format, slot, uint32_t(fetch.offset * 4));
  }
  if (freshLayout && byteNormals && (packedNormals || halfNormals)) ++stats_["vertex normals: integer bytes mixed with another format"];
  vertexLayout.valid = true;
  vertexLayout.slot_layouts.resize(slotFetch.size());
  std::vector<RenderVertexBufferView>& vertexViews = vertex_views_;
  vertexViews.clear();
  drawn_vertices_ = -1;
  for (uint32_t slot = 0; slot < slotFetch.size(); ++slot) {
    const xenos::VertexFetch fetch = xenos::DecodeVertexFetch(state, slotFetch[slot]);
    const uint32_t stride = guestStrides[slot], hostStride = inputSlots[slot].stride;
    const bool wide = !wideElements[slot].empty();
    if (static const char* vk = getenv("DASH_NGPU_VTXLOG"); vk && call.vs_key == strtoull(vk, nullptr, 16) && fetch.size) {  // diagnostic : mots du flux a chaque dessin du VS (cle hexa)
      static int logged = 0;
      if (logged++ < 200) {
        fprintf(stderr, "[vtxdata f%llu] count %u stride %u size %u :", (unsigned long long)frame_number_, call.count, stride, fetch.size);
        for (uint32_t i = 0; i < std::min(call.count, 12u); ++i)
          fprintf(stderr, " %08X", xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF) + size_t(i) * stride + 8));
        fputc('\n', stderr);
      }
    }
    if (dump_frame_ == frame_number_ && getenv("DASH_NGPU_VFLOG")) {  // debugging: vertex streams of the draw
      uint32_t w0 = 0;
      if (fetch.size && uint64_t(fetch.address & 0x1FFFFFFF) + 16 <= 0x20000000ull) w0 = xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF));
      fprintf(stderr, "[vflog f%llu vs %016llX] stream %u slot %u addr %08X size %u endian %u stride %u first %08X inl %d\n", (unsigned long long)frame_number_,
              (unsigned long long)call.vs_key, slot, slotFetch[slot], fetch.address, fetch.size, fetch.endian, stride, w0, call.inline_vertices ? 1 : 0);
    }
    if (dump_frame_ == frame_number_ && getenv("DASH_NGPU_UVLOG") && (call.vs_key & 0xFFFFFFFF) == 0xF6708141 && fetch.size && stride) {  // diagnostic : mot 0 de chaque sommet (demi-flottants)
      auto half = [](uint16_t v) {
        const uint32_t e = (v >> 10) & 31, m = v & 1023;
        float f = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? 65504.0f : std::ldexp(float(m | 1024), int(e) - 25);
        return (v & 0x8000) ? -f : f;
      };
      const uint32_t nv = fetch.size / stride;
      float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
      for (uint32_t i = 0; i < nv; ++i) {
        const uint32_t w = xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF) + size_t(i) * stride);
        const float u = half(uint16_t(w >> 16)), v = half(uint16_t(w & 0xFFFF));
        lo[0] = std::min(lo[0], u); hi[0] = std::max(hi[0], u); lo[1] = std::min(lo[1], v); hi[1] = std::max(hi[1], v);
        if (i < 48 || i % 100 == 0) fprintf(stderr, "[uvlog v%u] %08X u %g v %g | %08X %08X\n", i, w, u, v,
            stride >= 8 ? xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF) + size_t(i) * stride + 4) : 0u,
            stride >= 12 ? xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF) + size_t(i) * stride + 8) : 0u);
      }
      fprintf(stderr, "[uvlog] stream %u nv %u stride %u u [%g %g] v [%g %g] count %u start %u\n", slot, nv, stride, lo[0], hi[0], lo[1], hi[1], call.count, call.start);
    }
    auto convert = [&](uint8_t* data, uint32_t size, uint32_t endian) {
      xenos::SwapEndian(data, size, endian);
      for (const auto& [offset, flags] : narrowed[slot]) {
        const bool is_signed = flags & 1, is_integer = flags & 2;
        const int32_t exp_adjust = int32_t(flags << 18) >> 26;
        for (uint32_t vertex = 0; stride && (vertex + 1) * stride <= size; ++vertex) {
          uint8_t* p = data + vertex * stride + offset;
          uint32_t v;
          std::memcpy(&v, p, 4);
          v = ngpu_core::vertex_convert::IntToFloat(v, is_signed, is_integer, exp_adjust);
          std::memcpy(p, &v, 4);
        }
      }
      // Normals of other formats, in the 10_11_11 layout the shaders' normal fetch decodes.
      for (const auto& [offset, flags] : packed[slot]) {
        const uint32_t format = flags >> 1;
        const uint32_t bytes = format == xenos::k_16_16_16_16 ? 8 : 4;
        for (uint32_t vertex = 0; stride && vertex * stride + offset + bytes <= size; ++vertex) {
          uint8_t* p = data + vertex * stride + offset;
          uint32_t v[2] = {};
          std::memcpy(v, p, bytes);
          v[0] = ngpu_core::vertex_convert::ToNormal(v[0], v[1], format, flags & 1);
          std::memcpy(p, v, 4);
        }
      }
      for (const auto& [offset, dwords] : halfSwaps[slot]) {
        for (uint32_t vertex = 0; stride && (vertex + 1) * stride <= size; ++vertex) {
          uint8_t* p = data + vertex * stride + offset;
          if (dwords & kComponentPermutation) {   // octets hote x,y,z,w : composante d recoit la composante source (dwords >> 3d) & 7 (voir kComponentPermutation)
            const uint8_t b[4] = {p[0], p[1], p[2], p[3]};
            for (uint32_t d = 0; d < 4; ++d)
              if (const uint32_t from = (dwords >> (3 * d)) & 7; from < 4) p[d] = b[from];
            continue;
          }
          for (uint32_t d = 0; d < dwords; ++d, p += 4) {
            std::swap(p[0], p[2]);
            std::swap(p[1], p[3]);
          }
        }
      }
    };
    // The slot's own stream, from guest vertices already in host order.
    const uint32_t wideBytes = uint32_t(wideElements[slot].size()) * 16;
    const auto widen = [&](const uint8_t* data, uint32_t size) {
      wide_buffer_.resize(size_t(ngpu_core::vertex_convert::WideVertices(size, stride)) * wideBytes);
      ngpu_core::vertex_convert::WidenStream(data, size, stride, wideElements[slot], wide_buffer_.data());
    };
    if (rects) {
      // Rectangle list: v0, v1, v2 of each rectangle are read from the guest, converted, and a 4th vertex
      // (v1 + v2 - v0 on the float elements, v2 for the others) is appended: 4 vertices per rectangle.
      const uint8_t* source = call.inline_vertices ? call.inline_vertices : physical_ + (fetch.address & 0x1FFFFFFF);
      const size_t bytes = call.inline_vertices ? call.inline_size : fetch.size;
      const size_t firstVertex = call.inline_vertices ? 0 : call.start;
      // Sans index : les sommets qui tiennent dans le flux ; avec : un index hors flux lit des zeros.
      const uint32_t rectCount = !stride ? 0 : indexedRects ? rectTotal
          : uint32_t(std::min<size_t>(rectTotal, bytes > firstVertex * stride ? (bytes - firstVertex * stride) / stride / 3 : 0));
      std::vector<uint8_t> in(size_t(rectCount) * 3 * stride);
      for (size_t n = 0; n < size_t(rectCount) * 3; ++n) {
        const size_t vertex = indexedRects ? rectIndices[n] : firstVertex + n;
        if ((vertex + 1) * stride <= bytes) std::memcpy(&in[n * stride], source + vertex * stride, stride);
      }
      convert(in.data(), uint32_t(in.size()), call.inline_vertices ? 2 : fetch.endian);
      if (wide && rectCount) {
        widen(in.data(), uint32_t(in.size()));
        in.swap(wide_buffer_);
      }
      std::vector<uint8_t> out(size_t(rectCount) * 4 * hostStride);
      for (uint32_t r = 0; r < rectCount; ++r) {
        const uint8_t* v = in.data() + size_t(r) * 3 * hostStride;
        uint8_t* o = out.data() + size_t(r) * 4 * hostStride;
        std::memcpy(o, v, size_t(3) * hostStride);
        std::memcpy(o + 3 * hostStride, v + 2 * hostStride, hostStride);
        for (const auto& [offset, components] : rectFloats.size() > slot ? rectFloats[slot] : std::vector<std::pair<uint32_t, uint32_t>>{}) {
          for (uint32_t c = 0; c < components; ++c) {
            float a, b, d;
            std::memcpy(&a, v + offset + 4 * c, 4);
            std::memcpy(&b, v + hostStride + offset + 4 * c, 4);
            std::memcpy(&d, v + 2 * hostStride + offset + 4 * c, 4);
            const float e = b + d - a;
            std::memcpy(o + 3 * hostStride + offset + 4 * c, &e, 4);
          }
        }
      }
      if (out.empty()) out.resize(std::max({hostStride, wideBytes, 16u}));
      const uint64_t at = Allocate(out.data(), out.size(), 16);
      vertexViews.push_back({upload_->at(at), uint32_t(out.size())});
      continue;
    }
    if (call.inline_vertices) {
      // Inline vertices live in the command buffer: converted every time.
      convert_buffer_.assign(call.inline_vertices, call.inline_vertices + call.inline_size);
      convert(convert_buffer_.data(), call.inline_size, 2);
      if (wide) {
        widen(convert_buffer_.data(), call.inline_size);
        convert_buffer_.swap(wide_buffer_);
      }
      const uint32_t bytes = uint32_t(convert_buffer_.size());
      const uint64_t at = Allocate(convert_buffer_.data(), bytes, 16);
      vertexViews.push_back({upload_->at(at), bytes});
      continue;
    }
    // Guest vertex buffers are converted once and kept until written to.
    if (freshLayout) {
      uint64_t layout = XXH3_64bits_withSeed(halfSwaps[slot].data(),
                                             halfSwaps[slot].size() * sizeof(halfSwaps[slot][0]), stride);
      layout ^= XXH3_64bits(narrowed[slot].data(), narrowed[slot].size() * sizeof(narrowed[slot][0]));
      layout ^= XXH3_64bits_withSeed(packed[slot].data(), packed[slot].size() * sizeof(packed[slot][0]), 1);
      if (wide) layout ^= XXH3_64bits_withSeed(wideElements[slot].data(), wideElements[slot].size() * sizeof(wideElements[slot][0]), 2);
      vertexLayout.slot_layouts[slot] = layout;
    }
    const uint32_t address = fetch.address & 0x1FFFFFFF;
    const uint32_t size = StreamSize(call, address, fetch.size, stride);
    const uint32_t hostSize = wide && size ? ngpu_core::vertex_convert::WideVertices(size, stride) * wideBytes : size;
    const auto fill = [&](uint8_t* data) {
      convert(data, size, fetch.endian);
      if (!wide || !size) return;
      widen(data, size);
      convert_buffer_.swap(wide_buffer_);
    };
    const bool plain = !wide && narrowed[slot].empty() && packed[slot].empty() && halfSwaps[slot].empty();
    if (!export_live_.empty() && ExportOverlaps(address, size)) {
      // Flux dans une plage exportee : copie sur le GPU depuis la fenetre ; une autre conversion passe par la memoire invitee.
      // Demi-mots et octets permutes se convertissent aussi sur le GPU.
      std::vector<uint32_t> ops;
      for (const auto& [offset, dwords] : halfSwaps[slot]) {
        if (dwords & kComponentPermutation) ops.push_back(offset / 4 | (dwords & 0xFFF) << 8 | 0x01000000);
        else for (uint32_t d = 0; d < dwords; ++d) ops.push_back((offset / 4 + d) | 1u << 8);
      }
      const bool gpuConvert = !wide && narrowed[slot].empty() && packed[slot].empty() && ops.size() <= 16 &&
                              (ops.empty() || (stride && !(stride & 3) && stride <= 1020));
      const uint64_t source = gpuConvert ? ExportSource(address, size) : 0;
      const Swapped copy = source ? SwapExported(source, size, fetch.endian, stride, ops) : Swapped{};
      if (copy.buffer) {
        vertexViews.push_back({RenderBufferReference(copy.buffer, copy.offset), hostSize});
        continue;
      }
      export_retry_ = true;
      return;
    }
    const GuestRange range =
        GetGuestBuffer(address, size, vertexLayout.slot_layouts[slot] ^ fetch.endian, fetch.endian, plain, std::ref(fill), size != fetch.size,
                       hostSize);
    vertexViews.push_back({RenderBufferReference(range.buffer, range.offset), hostSize});
  }

  // Textures (resolved ones by address first) and samplers.
  SharedConstants shared;
  // Indexed fetches: the fetch constant's memory, in host order, for the shader to read.
  if (!vertexLayout.indexed.empty()) {
    uint32_t lastSlot = ~0u;
    uint64_t lastAddress = 0;
    uint32_t lastSize = 0;
    uint32_t lastSwap = 0;   // export lu dans sa fenetre : le shader remet les octets dans l'ordre
    for (const VertexLayout::Indexed& indexed : vertexLayout.indexed) {
      if (indexed.fetch_slot != lastSlot) {
        lastSlot = indexed.fetch_slot;
        const xenos::VertexFetch fetch = xenos::DecodeVertexFetch(state, indexed.fetch_slot);
        const uint32_t address = fetch.address & 0x1FFFFFFF;
        lastAddress = 0;
        lastSize = 0;
        lastSwap = 0;
        if (call.inline_vertices) {
          convert_buffer_.assign(call.inline_vertices, call.inline_vertices + call.inline_size);
          xenos::SwapEndian(convert_buffer_.data(), call.inline_size, 2);
          lastSize = call.inline_size;
          if (lastSize) {
            const uint64_t at = Allocate(convert_buffer_.data(), lastSize, 16);
            lastAddress = upload_address_ + at;
          }
        } else if (fetch.size && uint64_t(address) + fetch.size <= 0x20000000ull) {
          // The index is computed (particle = vertex / 4, plus an offset from a constant): not provably below the vertex count, hence the
          // margin on a shared stream. Past `size` the shader reads zeros.
          lastSize = StreamSize(call, address, fetch.size, indexed.stride * 4, 64u << 10);
          if (!export_live_.empty() && ExportOverlaps(address, lastSize)) {
            lastAddress = ExportSource(address, lastSize);
            lastSwap = fetch.endian;
            if (!lastAddress) {
              export_retry_ = true;
              return;
            }
          } else {
            lastAddress = GuestBufferAddress(address, lastSize, fetch.endian, lastSize != fetch.size);
          }
        }
        ++stats_["indexed vertex fetches"];
      }
      SharedConstants::IndexedFetch& entry = shared.indexedFetches[indexed.element];
      entry.address_low = uint32_t(lastAddress);
      entry.address_high = uint32_t(lastAddress >> 32);
      entry.stride_format = (indexed.stride & 0xFF) | (indexed.format & 0x3F) << 8;
      entry.offset = indexed.offset;
      entry.size = lastSize;
      entry.flags = indexed.flags;
      entry.padding[0] = lastSwap;
    }
  }
  // Frontal PM4 : chaque fetch constante de sommets valide (type 3), donnees converties une fois par dessin (taille bornee).
  if (call.honor_vte || call.raw_fetch) {
    // Rectangles : sommets hote 4r + k, indice invite start + 3r + k ; sinon SV_VertexID inclut deja start.
    shared.vertexBase = rects && !indexedRects ? int32_t(call.start) : 0;
    // Flux lie (raw_fetch), 1 rectangle : le VS calcule lui-meme les coins d'apres l'indice 0..3 (le 4e, code -1, redonnait le coin 1 :
    // demi-curseur du Guide). Indices hote bruts.
    shared.vertexRects = rects && !indexedRects && !(call.raw_fetch && call.count == 3) ? 1u : 0u;
    // Listes de rectangles : le materiel complete (v0, v1, v2) par le 4e sommet oppose au coin d'angle droit (pivot P) : v_a + v_b - v_P.
    // xeVertexIndex / xeRawVertexFetch (shader) calculent v1 + v2 - v0 (pivot v0). Trials Fusion envoie (haut-gauche, haut-droite,
    // bas-droite) : pivot v1 (mesure 20/12 : 10 listes de rectangles de l'image, toutes v1). Les effacements z/stencil de la passe
    // G-buffer ne couvraient qu'un triangle de l'ecran (4e sommet hors du rectangle), le reste gardait la profondeur de la passe
    // precedente : toute la geometrie y etait rejetee. Pivot cherche sur les 2 premiers flottants du premier flux (position en tete,
    // pas = taille / nombre de sommets, flux dimensionne par le dessin) ; si non trouve : pivot v0 (avant). Les sommets du flux sont
    // permutes par rectangle (P, v_{P+1}, v_{P+2}) dans une copie propre au dessin : le shader et ses indices restent inchanges.
    std::vector<uint8_t> rectPivot;
    if (static const bool noRectPivot = getenv("DASH_NGPU_NORECTPIVOT") != nullptr; rects && !indexedRects && !noRectPivot && call.count >= 3 && call.count % 3 == 0 && call.count <= 3 * 4096) {
      for (uint32_t slot = 0; slot < 96; ++slot) {
        if ((state.U32(xenos::device::kFetchConstants + 8 * slot) & 3) != 3) continue;
        const xenos::VertexFetch fetch = xenos::DecodeVertexFetch(state, slot);
        const uint32_t address = fetch.address & 0x1FFFFFFF;
        const uint32_t stride = fetch.size / (call.start + call.count) / 4 * 4;  // octets, flux dimensionne par le dessin
        if (!fetch.size || fetch.size > (256u << 10) || uint64_t(address) + fetch.size > 0x20000000ull || stride < 8 ||
            uint64_t(stride) * (call.start + call.count) != fetch.size)
          break;  // premier flux valide seulement
        bool any = false;
        rectPivot.assign(call.count / 3, 0);
        for (uint32_t r = 0; r < call.count / 3; ++r) {
          float p[3][2];
          for (uint32_t i = 0; i < 3; ++i)
            for (uint32_t c = 0; c < 2; ++c) p[i][c] = xenos::LoadBEFloat(physical_ + address + size_t(call.start + 3 * r + i) * stride + 4 * c);
          float best = 0.05f;
          for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t j = (i + 1) % 3, k = (i + 2) % 3;
            const float ax = p[j][0] - p[i][0], ay = p[j][1] - p[i][1], bx = p[k][0] - p[i][0], by = p[k][1] - p[i][1];
            const float la = ax * ax + ay * ay, lb = bx * bx + by * by;
            if (!(la > 0 && lb > 0)) continue;
            const float cosine = std::fabs(ax * bx + ay * by) / std::sqrt(la * lb);
            if (cosine < best) best = cosine, rectPivot[r] = uint8_t(i);
          }
          any |= rectPivot[r] != 0;
        }
        if (!any) rectPivot.clear();
        else ++stats_["rect lists with pivot v1/v2 (4th vertex fixed)"];
        if (static const bool rectLog = getenv("DASH_NGPU_RECTLOG") != nullptr; rectLog && dump_frame_ == frame_number_)
          fprintf(stderr, "[rect f%llu vs %016llX] slot %u stride %u start %u count %u pivot0 %d\n", (unsigned long long)frame_number_,
                  (unsigned long long)call.vs_key, slot, stride, call.start, call.count, rectPivot.empty() ? -1 : int(rectPivot[0]));
        break;
      }
    }
    // (adresse, taille, boutisme) -> adresse hote : une conversion + une copie par image, pas par dessin (mesure RADV 19/12, Trials Fusion :
    // ~1000 dessins/image rechargeaient chaque fetch constante valide, memcpy + SwapEndian = ~40 % du fil de rendu). Comme les textures
    // (texture_generation_), la memoire invitee est lue une fois par image ; l'adresse hote reste valide jusqu'a la fin de l'image
    // (tampons de depassement retenus dans retired_buffers_).
    static const bool noFetchCache = getenv("DASH_NGPU_NOFETCHCACHE") != nullptr;  // essai diagnostic : une conversion par dessin (avant le 19/12)
    if (noFetchCache) pm4_fetch_uploads_.Clear();
    for (uint32_t slot = 0; slot < 96; ++slot) {
      if ((state.U32(xenos::device::kFetchConstants + 8 * slot) & 3) != 3) continue;
      const xenos::VertexFetch fetch = xenos::DecodeVertexFetch(state, slot);
      const uint32_t address = fetch.address & 0x1FFFFFFF;
      // Borne : toutes les fetch constantes valides sont envoyees a chaque dessin (rectangles de dashnui : 0x144 octets).
      if (!fetch.size || fetch.size > (256u << 10) || uint64_t(address) + fetch.size > 0x20000000ull) continue;
      const uint64_t key = uint64_t(address) | uint64_t(fetch.size) << 29 | uint64_t(fetch.endian) << 62;
      if (!export_live_.empty() && ExportOverlaps(address, fetch.size)) {
        const uint64_t source = rectPivot.empty() ? ExportSource(address, fetch.size) : 0;
        const Swapped copy = source ? SwapExported(source, fetch.size, fetch.endian) : Swapped{};
        if (!copy.buffer) {
          export_retry_ = true;
          return;
        }
        shared.rawFetches[slot] = {uint32_t(copy.address), uint32_t(copy.address >> 32), fetch.size, 0};
        continue;
      }
      if (!rectPivot.empty()) {  // liste de rectangles a pivot v1/v2 : copie propre au dessin, sommets permutes (voir plus haut)
        const uint32_t stride = fetch.size / (call.start + call.count) / 4 * 4;
        if (stride && uint64_t(stride) * (call.start + call.count) == fetch.size) {
          convert_buffer_.assign(physical_ + address, physical_ + address + fetch.size);
          xenos::SwapEndian(convert_buffer_.data(), fetch.size, fetch.endian);
          std::vector<uint8_t> record(3 * size_t(stride));
          for (uint32_t r = 0; r < rectPivot.size(); ++r) {
            const uint32_t pivot = rectPivot[r];
            if (!pivot) continue;
            uint8_t* v = convert_buffer_.data() + size_t(call.start + 3 * r) * stride;
            std::memcpy(record.data(), v, record.size());
            for (uint32_t i = 0; i < 3; ++i) std::memcpy(v + size_t(i) * stride, record.data() + size_t((pivot + i) % 3) * stride, stride);
          }
          const uint64_t at = Allocate(convert_buffer_.data(), fetch.size, 16);
          shared.rawFetches[slot] = {uint32_t(upload_address_ + at), uint32_t((upload_address_ + at) >> 32), fetch.size, 0};
          continue;
        }
      }
      const auto [sent, fresh] = pm4_fetch_uploads_.Insert(key);
      if (fresh) {
        const uint64_t at = Allocate(nullptr, fetch.size, 16);   // une seule passe : ces flux font l'essentiel des octets envoyes
        xenos::CopySwapEndian(upload_memory_ + at, physical_ + address, fetch.size, fetch.endian);
        *sent = upload_address_ + at;
      }
      shared.rawFetches[slot] = {uint32_t(*sent), uint32_t(*sent >> 32), fetch.size, 0};
    }
  }
  if (static const bool coherLog = getenv("DASH_NGPU_COHERLOG") != nullptr; coherLog) {  // diagnostic : dessins qui nomment une destination d'export memoire
    static int lines = 0;
    static std::set<std::tuple<uint64_t, uint64_t, uint32_t, uint32_t>> seen;
    uint32_t any = call.count >= 50000 ? 1u : 0u;
    for (uint32_t r = 0x2006; r <= 0x200D; ++r) any ^= state.Reg(r) * (r - 0x2005);
    static const bool every = getenv("DASH_NGPU_COHERLOG")[0] == '2';   // 2 : tous les dessins (sinon un par combinaison)
    if (any && (every || seen.emplace(call.vs_key, call.ps_key, call.count, any).second) && lines++ < 3000) {
      fprintf(stderr, "[coher f%llu] vs %016llX ps %016llX prim %u count %u mode %u regs", (unsigned long long)frame_number_, (unsigned long long)call.vs_key,
              (unsigned long long)call.ps_key, call.primitive, call.count, state.Reg(0x2208) & 7);
      for (uint32_t r = 0x2006; r <= 0x200D; ++r) fprintf(stderr, " %08X", state.Reg(r));
      fprintf(stderr, " | s0 %08X\n", state.Reg(0x4800 + 1));
    }
  }
  static const char* drawTex = getenv("DASH_NGPU_DRAWTEX");  // debugging: textures of each draw of the first frame after that many seconds
  static const auto processStart = StatClock::now();  // coarse: read on every draw while the bench holds DRAWTEX (hpet: 1 us each)
  static uint64_t drawTexFrame = 0;
  static double drawTexNext = drawTex ? atof(drawTex) : 0.0;
  if (drawTex && drawTexFrame != frame_number_ + 1 && drawTexFrame < frame_number_ &&
      StatClock::MsSince(processStart) >= drawTexNext * 1000.0) {
    drawTexFrame = frame_number_ + 1;  // next frame, in full
    drawTexNext += atof(drawTex);
  }
  if (drawTex && (drawTexFrame == frame_number_ || dump_frame_ == frame_number_)) {
    static uint64_t drawIndex = 0;
    fprintf(stderr, "[drawtex f%llu %llu] tile %d vs %016llX ps %016llX", (unsigned long long)frame_number_, (unsigned long long)drawIndex++,
            call.tile, (unsigned long long)call.vs_key, (unsigned long long)call.ps_key);
    fprintf(stderr, " prim %u count %u %s surface %08X color_info %08X blend %08X mask %08X", call.primitive, call.count,
            call.inline_vertices ? "inline" : "fetch", state.Reg(xenos::reg::RB_SURFACE_INFO), state.Reg(xenos::reg::RB_COLOR_INFO),
            state.Reg(xenos::reg::RB_BLENDCONTROL0), state.Reg(xenos::reg::RB_COLOR_MASK));
    fprintf(stderr, " depth_info %08X depthctl %08X vp(%g %g %g %g z %g %g) mode %08X", state.Reg(xenos::reg::RB_DEPTH_INFO),
            state.Reg(xenos::reg::RB_DEPTHCONTROL), state.RegF(xenos::reg::PA_CL_VPORT_XSCALE), state.RegF(xenos::reg::PA_CL_VPORT_XOFFSET),
            state.RegF(xenos::reg::PA_CL_VPORT_YSCALE), state.RegF(xenos::reg::PA_CL_VPORT_YOFFSET), state.RegF(xenos::reg::PA_CL_VPORT_ZSCALE),
            state.RegF(xenos::reg::PA_CL_VPORT_ZOFFSET), state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL));
    if (call.primitive == 1) fprintf(stderr, " pt %08X/%08X", state.Reg(0x2280), state.Reg(0x2281));
    fprintf(stderr, " vte %08X clip %08X sref %08X sref_bf %08X", state.Reg(0x2206), state.Reg(0x2204), state.Reg(0x210D), state.Reg(0x210C));
    fprintf(stderr, " scissor %d(%d,%d,%d,%d) wsc %08X %08X sscr %08X %08X", call.has_scissor ? 1 : 0, call.scissor[0], call.scissor[1], call.scissor[2],
            call.scissor[3], state.Reg(0x2081), state.Reg(0x2082), state.Reg(0x200E), state.Reg(0x200F));
    for (uint32_t r = 0x2006; r <= 0x200D; ++r)
      if (state.Reg(r)) fprintf(stderr, " coher%X=%08X", r - 0x2006, state.Reg(r));
    fprintf(stderr, " mrt %u ci1 %08X ci2 %08X ci3 %08X psout %X", call.color_targets, state.Reg(0x2003), state.Reg(0x2004), state.Reg(0x2005),
            ps ? unsigned(ps->color_outputs) : 0u);
    if (getenv("DASH_NGPU_REQLOG") && state.Reg(xenos::reg::RB_SURFACE_INFO) == 0x04000140u) {  // diagnostic : c16/c17 de chaque dessin de la passe de requetes VT
      float v[8];
      for (int k = 0; k < 8; ++k) v[k] = xenos::LoadBEFloat(state.data + xenos::device::kVertexConstants + 16 * 16 + 4 * k);
      fprintf(stderr, "[reqlog f%llu] vs %08X ps %08X count %u c16(%g %g %g %g) c17(%g %g %g %g)\n", (unsigned long long)frame_number_, uint32_t(call.vs_key),
              uint32_t(call.ps_key), call.count, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    if (static const char* dumpVs = getenv("DASH_NGPU_DUMPVC"); dumpVs && (dumpVs[0] == '*' || uint32_t(call.vs_key) == uint32_t(strtoul(dumpVs, nullptr, 16)))) {
      // debugging : constantes vertex (c0..c255) d'un dessin identifie par le poids faible de la cle du VS ; 4 impressions au plus (« * » : tous les dessins)
      static int printed = 0;
      if (dumpVs[0] == '*' || printed++ < 4) {
        fprintf(stderr, "[dumpvc f%llu] vs %016llX count %u:", (unsigned long long)frame_number_, (unsigned long long)call.vs_key, call.count);
        for (uint32_t r = 0; r < 256; ++r) {
          float v[4];
          for (int k = 0; k < 4; ++k) v[k] = xenos::LoadBEFloat(state.data + xenos::device::kVertexConstants + 16 * r + 4 * k);
          if (v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f || v[3] != 0.0f) fprintf(stderr, " c%u(%g %g %g %g)", r, v[0], v[1], v[2], v[3]);
        }
        fprintf(stderr, "\n");
      }
    }
    if (static const char* dumpPs = getenv("DASH_NGPU_DUMPPC"); dumpPs && (dumpPs[0] == '*' || uint32_t(call.ps_key) == uint32_t(strtoul(dumpPs, nullptr, 16)))) {
      // debugging : constantes pixel (c0..c255) non nulles d'un dessin identifie par le poids faible de la cle du PS ; 40 impressions au plus (« * » : tous les dessins)
      static int printed = 0;
      if (dumpPs[0] == '*' || printed++ < 40) {
        fprintf(stderr, "[dumppc f%llu] ps %016llX:", (unsigned long long)frame_number_, (unsigned long long)call.ps_key);
        for (uint32_t r = 0; r < 256; ++r) {
          float v[4];
          for (int k = 0; k < 4; ++k) v[k] = xenos::LoadBEFloat(state.data + xenos::device::kPixelConstants + 16 * r + 4 * k);
          if (v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f || v[3] != 0.0f) fprintf(stderr, " c%u(%g %g %g %g)", r, v[0], v[1], v[2], v[3]);
        }
        fprintf(stderr, "\n");
      }
    }
    if (call.inline_vertices && call.count && getenv("DASH_NGPU_DRAWTEX_VERTS")) {  // debugging: the vertices written by the game (first 4)
      const uint32_t words = call.inline_size / 4 / call.count;
      fprintf(stderr, " iv(%u words):", words);
      for (uint32_t v = 0; v < std::min(call.count, 4u); ++v) {
        fprintf(stderr, v ? " |" : "");
        for (uint32_t w = 0; w < std::min(words, 8u); ++w) fprintf(stderr, " %g", xenos::LoadBEFloat(call.inline_vertices + 4 * (v * words + w)));
      }
    }
    if (call.count <= 36 && getenv("DASH_NGPU_DRAWTEX_VERTS")) {  // debugging: vertex constants c0..c15 of a small (clear, light volume) draw
      fprintf(stderr, " vc:");
      for (uint32_t w = 0; w < (call.count <= 6 ? 24u : 64u); ++w) fprintf(stderr, " %g", xenos::LoadBEFloat(state.data + xenos::device::kVertexConstants + 4 * w));
    }
    if (static const char* dv = getenv("DASH_NGPU_DRAWTEX_VERTS"); dv && dv[0] == '2' && !call.inline_vertices && call.count > 6) {  // debugging: every valid vertex fetch (first 2 vertices' words)
      for (uint32_t slot = 0; slot < 96; ++slot) {
        if ((state.U32(xenos::device::kFetchConstants + 8 * slot) & 3) != 3) continue;
        const xenos::VertexFetch fetch = xenos::DecodeVertexFetch(state, slot);
        if (!fetch.size || uint64_t(fetch.address & 0x1FFFFFFF) + fetch.size > 0x20000000ull) continue;
        fprintf(stderr, " vf%u(%08X sz %u e%u):", slot, fetch.address, fetch.size, fetch.endian);
        uint64_t nonzero = 0, first = ~0ull;
        for (uint32_t w = 0; w < fetch.size / 4; ++w)
          if (xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF) + 4 * w)) { ++nonzero; if (first == ~0ull) first = w; }
        fprintf(stderr, " nz %llu first %lld :", (unsigned long long)nonzero, (long long)first);
        for (uint32_t w = 0; w < std::min<uint32_t>(fetch.size / 4, slot == 95 ? 60 : call.count <= 36 ? 96 : 16); ++w)
          fprintf(stderr, " %08X", xenos::LoadBE32(physical_ + (fetch.address & 0x1FFFFFFF) + 4 * w));
      }
    }
    if (static const char* dv = getenv("DASH_NGPU_DRAWTEX_VERTS"); dv && dv[0] == '2' && call.indices_size && !call.inline_indices && call.count > 6) {
      // debugging: indices (as the host reads them after the endian swap): first ones, maximum, number of out of range at 0xFFFF
      const uint8_t* ib = physical_ + (call.indices_address & 0x1FFFFFFF);
      const uint32_t width = call.indices_32bit ? 4 : 2, n = std::min<uint32_t>(call.count, call.indices_size / width);
      uint32_t maxIndex = 0, first[12] = {};
      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t v = width == 4 ? xenos::LoadBE32(ib + 4 * i) : (uint32_t(ib[2 * i]) << 8 | ib[2 * i + 1]);
        if (i < 12) first[i] = v;
        maxIndex = std::max(maxIndex, v);
      }
      fprintf(stderr, " ib(%08X n %u w %u start %u max %u):", call.indices_address, n, width, call.start, maxIndex);
      for (uint32_t i = 0; i < 12; ++i) fprintf(stderr, " %u", first[i]);
    }
    if (call.count <= 6 && !call.inline_vertices && getenv("DASH_NGPU_DRAWTEX_VERTS")) {  // debugging: first fetched words of a small (clear) draw
      for (uint32_t slot = 0; slot < 96; ++slot) {
        if ((state.U32(xenos::device::kFetchConstants + 8 * slot) & 3) != 3) continue;
        const xenos::VertexFetch fetch = xenos::DecodeVertexFetch(state, slot);
        if (!fetch.size || uint64_t(fetch.address & 0x1FFFFFFF) + fetch.size > 0x20000000ull) continue;
        fprintf(stderr, " vf%u(sz %u e%u start %u):", slot, fetch.size, fetch.endian, call.start);
        for (uint32_t w = 0; w < std::min<uint32_t>(fetch.size / 4, 18); ++w)
          fprintf(stderr, " %g", xenos::LoadBEFloat(physical_ + (fetch.address & 0x1FFFFFFF) + 4 * w));
        {  // les call.count sommets a partir de call.start (stride en mots de 32 bits)
          fprintf(stderr, " | verts:");
          const uint32_t st = 4;  // stride supposee 16 octets
          for (uint32_t v = 0; v < call.count && v < 4; ++v)
            for (uint32_t w = 0; w < st && w < 8; ++w) {
              const uint64_t off = (uint64_t(call.start + v) * st + w) * 4;
              if (off + 4 <= fetch.size) fprintf(stderr, " %g", xenos::LoadBEFloat(physical_ + (fetch.address & 0x1FFFFFFF) + off));
            }
        }
        break;
      }
    }
    if (call.inline_vertices && call.inline_size >= 48 && getenv("DASH_NGPU_DRAWTEX_VERTS")) {  // debugging: first inline words
      fprintf(stderr, " v:");
      for (uint32_t w = 0; w < std::min<uint32_t>(call.inline_size / 4, 1024); ++w) fprintf(stderr, " %08X", xenos::LoadBE32(call.inline_vertices + 4 * w));
    }
    for (uint32_t c = 0; c < 3; ++c) {  // constantes de pixel c0..c2 de l'ombre (teinte, fondu)
      const uint8_t* p = state.data + xenos::device::kPixelConstants + 16 * c;
      fprintf(stderr, " c%u(%g %g %g %g)", c, xenos::LoadBEFloat(p), xenos::LoadBEFloat(p + 4), xenos::LoadBEFloat(p + 8),
              xenos::LoadBEFloat(p + 12));
    }
    for (uint32_t slot = 0; slot < 20; ++slot) {  // 16-19 : textures des vertex shaders
      const xenos::TextureFetch t = xenos::DecodeTextureFetch(state, slot);
      if (t.valid) {
        fprintf(stderr, " s%u:%08X/%08X %ux%u f%u %s p%u sw%03X d%u z%u%s%s%s", slot, t.address, t.mip_address, t.width, t.height, t.format, t.tiled ? "T" : "L", t.pitch, t.swizzle, t.dimension, t.depth, t.stacked ? "S" : "", t.is_signed ? " sg" : (t.signs & 0x3F) == 0x3F ? " gamma" : t.signs ? " signes?" : "", t.is_integer ? " int" : "");
        if (t.exp_adjust) fprintf(stderr, " e%d", t.exp_adjust);
        if (getenv("DASH_NGPU_DRAWTEX_NZ")) {  // debugging: share of non-zero 32-bit words of the guest memory behind the texture (sampled)
          const uint32_t size = xenos::TextureByteSize(t);
          uint64_t nz = 0, total = 0;
          for (uint64_t o = 0; o + 4 <= size; o += 4 * 251, ++total) nz += xenos::LoadBE32(physical_ + (t.address & 0x1FFFFFFF) + o) != 0;
          fprintf(stderr, " nz%llu/%llu", (unsigned long long)nz, (unsigned long long)total);
        }
      }
    }
    fputc('\n', stderr);
  }
  // Emplacements 0-19 (16-19 : echantillonneurs de VS du frontal PM4), puis tables PS (0-15) et VS (registres 0-3).
  uint32_t t2d[20]{}, t3d[20]{}, tcube[20]{}, tsamp[20]{};
  // Fetch 16-19 : textures des vertex shaders (VTF) sur Xenos, pour les deux chemins (PM4 de dashnui et D3D). Le chemin D3D lisait les
  // fetch 0-3 : le cadre Kinect du menu (passes de points de dash, vs CE950F3EB8C7788D, profondeur k_16 entiere en fetch 16) lisait la
  // texture du pixel shader (halo 32x32) et exportait des contours sans profondeur (cadre noir).
  for (uint32_t slot = 0; slot < 20u; ++slot) {
    // A fetch constant already seen, with no texture changed since.
    const uint8_t* fetchConstant = state.data + xenos::device::kFetchConstants + 24 * slot;
    uint32_t words[3];
    std::memcpy(words, fetchConstant, 12);
    // The tile only matters for a texture with an image per tile; none in most games.
    const int32_t tile = tile_images_.empty() ? -1 : call.tile;
    const Shader* const reader = slot < 16 ? ps : vs;
    const uint16_t filters = reader ? reader->filters.slot[slot] : ngpu_core::kKeepFilters;
    SlotBinding& binding = bindings_[((words[0] * 2654435761u) ^ (words[1] * 40503u) ^ words[2] ^ (uint32_t(tile + 1) << 22) ^ (uint32_t(filters) << 23)) >> 22];
    if (!call.exact_textures && binding.generation == texture_generation_ && binding.tile == tile && binding.filters == filters &&
        !std::memcmp(binding.fetch, fetchConstant, 24)) {
      t2d[slot] = binding.texture_2d;
      t3d[slot] = binding.texture_3d;
      tcube[slot] = binding.texture_cube;
      tsamp[slot] = binding.sampler;
      continue;
    }
    xenos::TextureFetch t = xenos::DecodeTextureFetch(state, slot);
    if (!t.valid) continue;
    if (const xenos::TextureFetch constant = t; ngpu_core::ApplyFetchFilters(filters, t)) {
      static const bool detail = std::getenv("DASH_NGPU_STATS") != nullptr;  // champs : mag min mip aniso
      const auto fields = [](const xenos::TextureFetch& f) {
        return std::to_string(f.mag_filter) + std::to_string(f.min_filter) + std::to_string(f.mip_filter) + std::to_string(f.aniso_filter);
      };
      ++stats_[detail ? "texture filter forced by the shader: " + fields(constant) + " -> " + fields(t) + " format " + std::to_string(t.format) +
                            " dimension " + std::to_string(t.dimension) + (slot < 16 ? " ps" : " vs")
                      : std::string("texture filter forced by the shader")];
    }
    uint32_t offset_bytes = 0;  // guest texture only: a resolved image keeps its own encoding
    bool signs_applied = false;
    uint32_t image = t.address;  // key in resolved_
    const bool depth_format = t.format == 22 || t.format == 23;
    if (depth_format) depth_fetched_ = true;
    Texture* const composed = unscaled_ ? nullptr : ComposeResolved(t);
    if (!tile_images_.empty()) {
      if (auto own = tile_images_.find(t.address); own != tile_images_.end()) {
        if (tile >= 0 && (own->second >> tile & 1)) image |= uint32_t(tile + 1);
        else if (tile < 0) ++stats_["texture resolved per tile read by a draw of all tiles (first tile's image)"];
      }
    }
    auto resolved = resolved_.find(image);
    if (resolved != resolved_.end() && watcher_ &&
        watcher_->Dirty(t.address & 0x1FFFFFFF, resolved->second.resolved_size,
                        resolved->second.watch_stamp)) {
      // Written by the game since it was resolved: the guest texture now.
      RetireResolved(resolved->second);
      resolved_.erase(resolved);
      resolved = resolved_.end();
      for (const uint32_t tag : {0x80000000u, 0x40000000u})
        if (auto stale = resolved_.find(image | tag); stale != resolved_.end()) {
          RetireResolved(stale->second);
          resolved_.erase(stale);
        }
      ++texture_generation_;
      ++stats_["resolved textures overwritten by the game"];
    }
    // Gardee par KeepResolved : seulement pour un fetch 2D du format equivalent et de la taille de la cible, sinon la memoire.
    // Resolve couleur d'une surface a l'echelle N : la copie moyennee a la taille invitee sert les fetchs de la taille invitee.
    auto color_copy = resolved != resolved_.end() && !(resolved->second.pm4_guest_format && DirectUsable(resolved->second, t)) ? resolved_.find(image | 0x40000000u)
                                                                                                                                : resolved_.end();
    const bool color_copy_usable = color_copy != resolved_.end() && color_copy->second.texture && DirectUsable(color_copy->second, t);
    const bool resolved_usable =
        t.dimension <= 1 && !t.stacked && resolved != resolved_.end() && !(resolved->second.pm4 && !resolved->second.pm4_guest_format) &&
        (!resolved->second.pm4_guest_format || DirectUsable(resolved->second, t));
    // Cible 8_8_8_8_GAMMA : le materiel y ecrit la courbe gamma, l'hote garde la valeur lineaire. Lue avec le signe gamma : rien a
    // convertir ; sans lui le shader attend les octets gamma (composite de la fumee de Trials Evolution : rgb * rgb), remis a la lecture.
    bool linear_stored =
        composed ? composed->linear_stored : (color_copy_usable || resolved_usable) && resolved != resolved_.end() && resolved->second.linear_stored;
    // Profondeur lue en k_24_8 / k_24_8_FLOAT : la copie flottante de la derniere resolution de profondeur a cette adresse.
    const bool depth_fetch = t.dimension == 1 && !t.stacked && depth_format;
    auto depth_copy = depth_fetch ? resolved_.find(image | 0x80000000u) : resolved_.end();
    // Image resolue a l'echelle de rendu : les coordonnees en texels du shader restent invitees (kRenderScaledTexture).
    const auto scaled = [&](const Texture& image) {
      const bool render = render_scale_ != 1.0f || render_wide_ != 1.0f;
      return render && image.scale == render_scale_ && image.scale_x == render_scale_ * render_wide_ ? kRenderScaledTexture : 0u;
    };
    if (static const char* bk = getenv("DASH_NGPU_BINDLOG"); bk && call.vs_key == strtoull(bk, nullptr, 16)) {  // diagnostic : texture reellement liee (cle de VS hexa)
      const Texture* chosen = depth_copy != resolved_.end() && depth_copy->second.texture && resolved != resolved_.end() ? &depth_copy->second
                              : color_copy_usable ? &color_copy->second
                              : resolved_usable ? &resolved->second : nullptr;
      fprintf(stderr, "[bindlog f%llu] slot %u %08X %ux%u f%u signes %02X exp %d : %s hote %ux%u fmt %d ; resolu %s, copie profondeur %s\n", (unsigned long long)frame_number_, slot, t.address, t.width,
              t.height, t.format, t.signs, t.exp_adjust, chosen == (depth_copy != resolved_.end() ? &depth_copy->second : nullptr) && chosen ? "copie flottante de profondeur" : chosen ? "image resolue" : ServesFromResolved(t) ? "image resolue convertie" : "memoire invitee",
              chosen ? chosen->width : 0, chosen ? chosen->height : 0, chosen ? int(chosen->format) : -1, resolved != resolved_.end() ? "oui" : "non",
              depth_copy != resolved_.end() ? "oui" : "non");
      if (resolved != resolved_.end())
        fprintf(stderr, "[bindlog] %08X resolu %ux%u echelle %.2f fmt %d pm4 %d invite %03X couvre %ux%u serie %llu lineaire %d\n", t.address, resolved->second.width, resolved->second.height,
                resolved->second.scale, int(resolved->second.format), int(resolved->second.pm4), resolved->second.gpu_guest_format, resolved->second.cover_w,
                resolved->second.cover_h, (unsigned long long)resolved->second.serial, int(linear_stored));
    }
    if (resolved_usable && !resolved->second.pm4 && t.exp_adjust && !(t.format == 25 && t.is_signed))
      ++stats_["resolved texture read with an exponent (ignored), format " + std::to_string(t.format) + " exponent " + std::to_string(t.exp_adjust)];
    if (composed) {
      (composed->dimension == 3   ? tcube
       : composed->dimension == 2 ? t3d
                                  : t2d)[slot] = composed->index | (composed->dimension == 1 ? scaled(*composed) : 0u);
    } else if (depth_copy != resolved_.end() && depth_copy->second.texture && resolved != resolved_.end()) {
      t2d[slot] = ResolvedIndex(depth_copy->second, t.swizzle) | scaled(depth_copy->second);
    } else if (color_copy_usable) {
      t2d[slot] = ResolvedIndex(color_copy->second, t.swizzle) | scaled(color_copy->second);
    } else if (resolved_usable) {
      if (static const bool keep_log = getenv("DASH_NGPU_PM4KEEP_LOG") != nullptr; keep_log && resolved->second.pm4_guest_format) {
        static std::set<uint64_t> seen;
        if (seen.insert(uint64_t(t.address) << 16 ^ t.swizzle ^ uint64_t(slot) << 12).second)
          fprintf(stderr, "[pm4keep] slot %u %08X %ux%u fmt %u endian %u pitch %u swz %03X signed %u int %u clamp %u/%u filtre %u/%u hote %ux%u fmt %d\n",
                  slot, t.address, t.width, t.height, t.format, t.endian, t.pitch, t.swizzle, t.is_signed, t.is_integer, t.clamp[0], t.clamp[1],
                  t.mag_filter, t.min_filter, resolved->second.width, resolved->second.height, int(resolved->second.format));
      }
      t2d[slot] = ResolvedIndex(resolved->second, t.swizzle) | scaled(resolved->second);
    } else if (Texture* texture = GetGuestTexture(t, call.exact_textures)) {
      (texture->dimension == 3   ? tcube
       : texture->dimension == 2 ? t3d
                                 : t2d)[slot] = texture->index;
      if (texture->gpu_serials.empty()) offset_bytes = texture->offset_bytes;
      linear_stored = texture->linear_stored;
      signs_applied = texture->signs_applied;
    }
    uint32_t& bound = (t.dimension == 3 ? tcube : t.dimension == 2 || t.stacked ? t3d : t2d)[slot];
    if (!signs_applied) bound |= SignBits(t, offset_bytes);
    if (const uint32_t gamma = GammaComponents(t); gamma && !linear_stored) {
      bound |= gamma << XE_GAMMA_COMPONENTS_SHIFT;  // xeGammaToLinear
    } else if (linear_stored && !gamma) {
      static const bool off = getenv("DASH_NGPU_NOGAMMAENCODE") != nullptr;  // comparaison A/B
      if (!off) bound |= xenos::ColorComponents(t) << XE_ENCODED_COMPONENTS_SHIFT;  // xeGammaToLinear (sens inverse)
      ++stats_["8_8_8_8_GAMMA target read without the gamma sign (curve applied on read)"];
    }
    if (!t.is_signed && !offset_bytes && xenos::SignComponents(t, 1))
      ++stats_["texture signs " + std::to_string(t.signs) + " format " + std::to_string(t.format) + " (signed components read as unsigned)"];
    tsamp[slot] = GetSampler(t);
    std::memcpy(binding.fetch, fetchConstant, 24);
    binding.tile = tile;
    binding.filters = filters;
    binding.generation = texture_generation_;
    binding.texture_2d = t2d[slot];
    binding.texture_3d = t3d[slot];
    binding.texture_cube = tcube[slot];
    binding.sampler = tsamp[slot];
  }  std::memcpy(shared.texture2DIndices, t2d, sizeof shared.texture2DIndices);
  std::memcpy(shared.texture3DIndices, t3d, sizeof shared.texture3DIndices);
  std::memcpy(shared.textureCubeIndices, tcube, sizeof shared.textureCubeIndices);
  std::memcpy(shared.samplerIndices, tsamp, sizeof shared.samplerIndices);
  {
    constexpr uint32_t first = 16u;
    std::memcpy(shared.vsTexture2DIndices, t2d + first, sizeof shared.vsTexture2DIndices);
    std::memcpy(shared.vsTexture3DIndices, t3d + first, sizeof shared.vsTexture3DIndices);
    std::memcpy(shared.vsTextureCubeIndices, tcube + first, sizeof shared.vsTextureCubeIndices);
    std::memcpy(shared.vsSamplerIndices, tsamp + first, sizeof shared.vsSamplerIndices);
  }


  // Targets.
  Texture& color = GetColorSurface(state);
  Texture& depth = GetDepthSurface(state);
  if (call.honor_vte && (state.Reg(0x2200) & 3)) AliasColorToDepth(state, depth);  // RB_DEPTHCONTROL : stencil ou z actif
  if (static const char* sdump = getenv("DASH_NGPU_STENCILDUMP"); sdump && call.honor_vte && dump_frame_ == frame_number_) {
    // diagnostic : plan de stencil de l'image de profondeur juste avant le 1er dessin de chaque famille (G-buffer, marquage de lumiere, lumiere)
    static uint64_t doneFrame = 0;
    static uint32_t doneMask = 0;
    static bool clear1Seen = false;
    if (doneFrame != frame_number_) doneFrame = frame_number_, doneMask = 0, clear1Seen = false;
    const uint32_t dc = state.Reg(xenos::reg::RB_DEPTHCONTROL);
    const uint32_t surf = state.Reg(xenos::reg::RB_SURFACE_INFO);
    const char* tag = nullptr;
    uint32_t bit = 0;
    if (dc == 0x00008777 && surf == 0x10000410 && !clear1Seen) tag = "clr1", bit = 1, clear1Seen = true;
    else if (dc == 0x00008777 && surf == 0x08020208 && clear1Seen) tag = "clr2", bit = 2;
    else if (dc == 0x007087E7) tag = "gbuf", bit = 4;
    else if (dc == 0x00744FE3) tag = "mark", bit = 8;
    else if (dc == 0x005005E1) tag = "light", bit = 16;
    if (tag && !(doneMask & bit)) {
      doneMask |= bit;
      DumpStencil(depth, tag);
    }
    static bool tracing = false;  // DASH_NGPU_STENCILTRACE=1 : histogramme du stencil avant chaque dessin entre le 1er marquage et la 1re lumiere
    if (getenv("DASH_NGPU_STENCILTRACE")) {
      if (tag && tag[0] == 'm' && (doneMask & 8) && !tracing) tracing = true;
      if (tag && tag[0] == 'l') tracing = false;
      if (tracing) {
        fprintf(stderr, "[stenciltrace] vs %08X prim %u count %u surf %08X ci %08X depthctl %08X sref %08X : ", uint32_t(call.vs_key), call.primitive, call.count,
                surf, state.Reg(xenos::reg::RB_COLOR_INFO), dc, state.Reg(0x210D));
        DumpStencil(depth, "trace", false);
      }
    }
  }
  uint32_t colorTargets = std::clamp(call.color_targets, 1u, 4u);
  if (!call.color_targets && ps) {
    const uint32_t mask = state.Reg(xenos::reg::RB_COLOR_MASK);
    for (uint32_t t = 1; t < 4; ++t)
      if (((ps->color_outputs >> t) & 1) && ((mask >> (4 * t)) & 0xF)) colorTargets = t + 1;
  }
  Texture* colors[4] = {&color, nullptr, nullptr, nullptr};
  // Contenu lineaire a la place de la courbe gamma (Texture::linear_stored) : selon le format du dernier dessin qui ecrit la surface.
  const auto mark_gamma = [&](Texture& target, uint32_t index) {
    static constexpr uint32_t kColorInfo[4] = {xenos::reg::RB_COLOR_INFO, 0x2003, 0x2004, 0x2005};
    if ((state.Reg(xenos::reg::RB_COLOR_MASK) >> (4 * index)) & 0xF) target.linear_stored = ((state.Reg(kColorInfo[index]) >> 16) & 0xF) == 1;
  };
  mark_gamma(color, 0);
  if (colorTargets > 1) {  // MRT (frontal PM4) : cibles 1..3 = RB_COLOR1/2/3_INFO
    RenderTexture* attachments[4] = {color.texture.get()};
    for (uint32_t t = 1; t < colorTargets; ++t) {
      colors[t] = &GetColorSurface(state, t);
      mark_gamma(*colors[t], t);
      attachments[t] = colors[t]->texture.get();
      // Cibles inutilisees du jeu (RB_COLORn_INFO a 0) : deux fois la meme surface, interdit par Vulkan (G-buffer de Trials
      // Fusion entierement noir) ; la liste s'arrete au premier doublon.
      if (std::find(attachments, attachments + t, attachments[t]) != attachments + t) {
        colorTargets = t;
        break;
      }
    }
    SetTargetsMrt(attachments, colorTargets, depth.texture.get());
    ++stats_["draws (MRT)"];
  } else {
    SetTargets(color.texture.get(), depth.texture.get());
  }
  SetMainLayout();
  if (drawTex && dump_frame_ == frame_number_ && call.honor_vte)   // diagnostic (DASH_NGPU_DRAWTEX + RESOLVEDUMP) : images de ce dessin
    fprintf(stderr, "[drawrt f%llu] color0 img %u (%ux%u scale %g) color1 img %d depth img %u mask %08X\n", (unsigned long long)frame_number_,
            color.index, color.width, color.height, color.scale, colors[1] ? int(colors[1]->index) : -1, depth.index, state.Reg(xenos::reg::RB_COLOR_MASK));

  // Pipeline.
  const uint32_t depthControl = state.Reg(xenos::reg::RB_DEPTHCONTROL);
  const uint32_t blendControl = state.Reg(xenos::reg::RB_BLENDCONTROL0);
  const uint32_t colorControl = state.Reg(xenos::reg::RB_COLORCONTROL);
  // La clé du cache hache les OCTETS de la description : le remplissage entre les champs doit être nul. Non initialisé
  // (restes de pile), il donnait une clé différente pour le même état, donc un pipeline recréé sans fin (18 Mo/s avec
  // l'avatar à l'écran, mesuré le 12/12).
  alignas(RenderGraphicsPipelineDesc) unsigned char descStorage[sizeof(RenderGraphicsPipelineDesc)] = {};
  RenderGraphicsPipelineDesc& desc = *new (descStorage) RenderGraphicsPipelineDesc;
  desc.pipelineLayout = layout_.get();
  desc.vertexShader = vs->shader.get();
  desc.pixelShader = ps ? LinkedPixelShader(*vs, call.vs_key, *ps, call.ps_key, state) : nullptr;
  desc.depthEnabled = (depthControl >> 1) & 1;
  desc.depthWriteEnabled = (depthControl >> 2) & 1;
  desc.depthFunction = RenderComparisonFunction(((depthControl >> 4) & 7) + 1);
  static const bool noDepthTest = getenv("DASH_NGPU_NODEPTHTEST") != nullptr;  // essai diagnostic (dessins PM4)
  if (noDepthTest && call.honor_vte) desc.depthEnabled = false;
  // Stencil (RB_DEPTHCONTROL bit 0; front func/fail/zpass/zfail at 8/11/14/17,
  // back at 20/23/26/29 when bit 7; RB_STENCILREFMASK ref/mask/writemask).
  static const bool noStencil = getenv("DASH_NGPU_NOSTENCIL") != nullptr;  // essai diagnostic (dessins PM4)
  desc.stencilEnabled = (depthControl & 1) && !(noStencil && call.honor_vte);
  if (desc.stencilEnabled) {
    const uint32_t refMask = state.Reg(0x210D);
    desc.stencilReference = refMask & 0xFF;
    desc.stencilReadMask = (refMask >> 8) & 0xFF;
    desc.stencilWriteMask = (refMask >> 16) & 0xFF;
    desc.stencilFrontFace = StencilFace((depthControl >> 8) & 7, (depthControl >> 11) & 7,
                                        (depthControl >> 14) & 7, (depthControl >> 17) & 7);
    desc.stencilBackFace = (depthControl >> 7) & 1
                               ? StencilFace((depthControl >> 20) & 7, (depthControl >> 23) & 7,
                                             (depthControl >> 26) & 7, (depthControl >> 29) & 7)
                               : desc.stencilFrontFace;
  }
  if (static const char* ovr = getenv("DASH_NGPU_STENCILOVR"); ovr && call.honor_vte && desc.stencilEnabled && depthControl == 0x005005E1) {
    // diagnostic : fichier "func ref mask(hex)" remplace le test de stencil des passes de lumiere NOTEQUAL 0 (relu a chaque dessin)
    if (FILE* f = fopen(ovr, "r")) {
      unsigned fn = 0, ref = 0, mask = 0;
      if (fscanf(f, "%u %x %x", &fn, &ref, &mask) == 3) {
        desc.stencilReference = ref;
        desc.stencilReadMask = mask;
        desc.stencilFrontFace.compareFunction = desc.stencilBackFace.compareFunction = RenderComparisonFunction(fn + 1);
      }
      fclose(f);
    }
  }
  // Face avant du Xenos = sens horaire si PA_SU_SC_MODE_CNTL bit 2, anti-horaire sinon ; plume rasterise toujours en sens horaire (viewport
  // inverse) : face avant Vulkan = face avant Xenos seulement si le bit 2 est a 1 (voir cullMode plus bas, meme regle). Avec le bit 2 a 0,
  // les operations de stencil avant / arriere sont a echanger. Trials Fusion, passe de lumiere : plein ecran a face avant anti-horaire,
  // z EQUAL (z = sol), zfail INCR_WRAP en avant et KEEP en arriere (RB_DEPTHCONTROL 007C07A3) = +1 sur tout pixel non ciel : le stencil
  // restait a 0 (operations arriere appliquees), les 46 dessins NOTEQUAL 0 qui suivent n'eclairaient rien.
  if (static const bool noFaceSwap = getenv("DASH_NGPU_NOSTENCILFACESWAP") != nullptr;
      !noFaceSwap && desc.stencilEnabled && ((depthControl >> 7) & 1) && !(state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL) & 4))
    std::swap(desc.stencilFrontFace, desc.stencilBackFace);
  if (static const bool stencilSwap = getenv("DASH_NGPU_STENCILSWAP") != nullptr; stencilSwap && call.honor_vte && desc.stencilEnabled)  // essai diagnostic
    std::swap(desc.stencilFrontFace, desc.stencilBackFace);
  // PA_CL_CLIP_CNTL (0x2204) bit 16 CLIP_DISABLE : frontal PM4 (dashnui) sans decoupage. Ses rectangles portent un drapeau de sommet en z
  // (v0 0, v1/v2 1, quatrieme sommet v1 + v2 - v0 = 2) : decoupes en z > 1, les tuiles des parties du corps ne produisaient aucun pixel.
  const bool clipDisabled = call.honor_vte && ((state.Reg(0x2204) >> 16) & 1);
  desc.depthClipEnabled = !clipDisabled;
  if (call.honor_vte) ++stats_[clipDisabled ? "PM4 draws without clipping" : "PM4 draws with clipping"];
  desc.dynamicDepthBiasEnabled = true;
  desc.primitiveTopology = topology;
  // PA_SU_SC_MODE_CNTL: cull front, cull back, and the front face (clockwise when
  // set), all seen through the flipped viewport plume is always clockwise for.
  const uint32_t cullBits = state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL) & 3;
  const bool frontClockwise = state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL) & 4;
  if (cullBits == 0 || cullBits == 3) {
    desc.cullMode = RenderCullMode::NONE;
  } else {
    const bool front = (cullBits == 1) == frontClockwise;
    // Frontal PM4 : listes de rectangles (developpees ici en triangles, sens non garanti) jamais eliminees.
    desc.cullMode = (call.honor_vte && call.primitive == 8) ? RenderCullMode::NONE : front ? RenderCullMode::FRONT : RenderCullMode::BACK;
  }
  // PA_SU_SC_MODE_CNTL bits 3-4 : mode double ; bits 5-7 / 8-10 : points, lignes ou triangles des faces avant / arriere. Vulkan n'a
  // qu'un mode : celui de la face avant, sauf si elle est eliminee.
  const uint32_t modeCntlFill = state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL);
  if (((modeCntlFill >> 3) & 3) && !rects) {
    const uint32_t type = (modeCntlFill >> (cullBits == 1 ? 8 : 5)) & 7;
    if (type < 2) {
      desc.fillMode = type == 0 ? RenderFillMode::POINT : RenderFillMode::LINE;
      ++stats_["draws with a point or line fill mode"];
    }
  }
  desc.renderTargetCount = colorTargets;
  desc.depthTargetFormat = depth.format;
  // PA_SU_LINE_CNTL (0x2282) bits 0-15 : demi-largeur en 12.4, soit largeur = valeur / 8 pixels invites ; 0 (jamais ecrit) = 1 pixel.
  if (desc.fillMode == RenderFillMode::LINE || topology == RenderPrimitiveTopology::LINE_LIST || topology == RenderPrimitiveTopology::LINE_STRIP) {
    const uint32_t width = state.Reg(0x2282) & 0xFFFF;
    desc.lineWidth = std::max(1.0f, (width ? float(width) / 8.0f : 1.0f) * color.scale);
  }
  // RB_BLENDCONTROL0..3 (0x2201, 0x2209, 0x220A, 0x220B) ; RB_COLOR_MASK : 4 bits par cible.
  static constexpr uint32_t kBlendControl[4] = {xenos::reg::RB_BLENDCONTROL0, 0x2209, 0x220A, 0x220B};
  for (uint32_t t = 0; t < colorTargets; ++t) {
    const uint32_t control = t ? state.Reg(kBlendControl[t]) : blendControl;
    desc.renderTargetFormat[t] = colors[t]->format;
    RenderBlendDesc& b = desc.renderTargetBlend[t];
    b.srcBlend = BlendFactor(control & 0x1F);
    b.blendOp = BlendOp((control >> 5) & 7);
    b.dstBlend = BlendFactor((control >> 8) & 0x1F);
    b.srcBlendAlpha = BlendFactor((control >> 16) & 0x1F);
    b.blendOpAlpha = BlendOp((control >> 21) & 7);
    b.dstBlendAlpha = BlendFactor((control >> 24) & 0x1F);
    b.blendEnabled = !(b.srcBlend == RenderBlend::ONE && b.dstBlend == RenderBlend::ZERO && b.blendOp == RenderBlendOperation::ADD &&
                       b.srcBlendAlpha == RenderBlend::ONE && b.dstBlendAlpha == RenderBlend::ZERO && b.blendOpAlpha == RenderBlendOperation::ADD);
    b.renderTargetWriteMask = uint8_t((state.Reg(xenos::reg::RB_COLOR_MASK) >> (4 * t)) & 0xF);
    if (!ps || !((ps->color_outputs >> t) & 1)) {
      b.renderTargetWriteMask = 0;  // cible non exportee par le pixel shader, ou aucun pixel shader : intacte (Xenos)
      if (t && ps) ++stats_["MRT targets not exported by the pixel shader (kept)"];
    }
  }
  RenderBlendDesc& blend = desc.renderTargetBlend[0];
  uint32_t specConstants = packedNormals ? SPEC_CONSTANT_R11G11B10_NORMAL : 0;
  if (halfNormals) specConstants |= SPEC_CONSTANT_HALF_NORMAL;
  if (byteNormals) specConstants |= SPEC_CONSTANT_BYTE_NORMAL;
  specConstants |= (call.clip_mask & 0x3F) << SPEC_CONSTANT_CLIP_PLANES_SHIFT;
  // Test alpha (RB_COLORCONTROL bit 3, fonction bits 0-2 : 0 jamais, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 toujours = aucun test ;
  // dashnui : passes de classification qui ecrivent alpha 0 avec la fonction 7). La fonction va au shader (xeAlphaTest) : lue comme >=,
  // « > 0 » (grillages, feuillages, effets) laissait passer les texels transparents, qui ecrivaient la profondeur.
  const uint32_t alphaFunc = colorControl & 7;
  if (((colorControl >> 3) & 1) && alphaFunc != 7) {
    specConstants |= SPEC_CONSTANT_ALPHA_TEST | alphaFunc << SPEC_CONSTANT_ALPHA_FUNC_SHIFT;
    static constexpr const char* kAlphaStats[7] = {"alpha test never", "alpha test <", "alpha test ==", "alpha test <=",
                                                   "alpha test >", "alpha test !=", "alpha test >="};
    ++stats_[kAlphaStats[alphaFunc]];
  }
  if ((colorControl >> 4) & 1) {
    specConstants |= SPEC_CONSTANT_ALPHA_TO_MASK;
    ++stats_["draws with alpha to mask"];
  }
  if (AuditEnabled()) {  // DASH_NGPU_AUDIT=1 : etats du Xenos sans equivalent ici, comptes par dessin
    const uint32_t modeCntl = state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL);
    ++stats_["audit: primitive " + std::to_string(call.primitive) + (call.indices_size ? " indexed" : "")];
    ++stats_["audit: msaa " + std::to_string((state.Reg(xenos::reg::RB_SURFACE_INFO) >> 16) & 3)];
    if (call.primitive == 1) ++stats_["audit: point size " + std::to_string(state.Reg(0x2280))];
    // PA_SU_LINE_CNTL (0x2282) des lignes ; SQ_INTERPOLATOR_CNTL (0x2182) bits 0-15 = param_shade ; bit 19 : sommet provocant = dernier.
    if (call.primitive == 2 || call.primitive == 3 || call.primitive == 12) ++stats_["audit: line width " + std::to_string(state.Reg(0x2282))];
    ++stats_["audit: param_shade " + std::to_string(state.Reg(0x2182) & 0xFFFF)];
    if ((modeCntl >> 19) & 1) ++stats_["audit: provoking vertex last"];
    if (ps)
      for (const ngpu_core::Interpolator& in : ps->interpolators)
        if (!((state.Reg(0x2182) >> in.reg) & 1)) {
          ++stats_["audit: pixel input with param_shade bit clear"];
          break;
        }
    if ((modeCntl >> 21) & 1) ++stats_["audit: primitive reset index " + std::to_string(state.Reg(0x2103)) + " primitive " + std::to_string(call.primitive)];
    static constexpr uint32_t kInfo[4] = {0x2001, 0x2003, 0x2004, 0x2005};
    for (uint32_t t = 0; t < colorTargets; ++t) {
      const int32_t bias = int32_t(state.Reg(kInfo[t]) << 6) >> 26;
      if (bias) ++stats_["audit: target exponent bias " + std::to_string(bias)];
    }
  }
  RenderSpecConstant spec(0, specConstants);
  desc.specConstants = &spec;
  desc.specConstantsCount = 1;
  desc.inputSlots = inputSlots.data();
  desc.inputSlotsCount = uint32_t(inputSlots.size());
  desc.inputElements = inputElements.data();
  desc.inputElementsCount = uint32_t(inputElements.size());
  uint64_t key = XXH3_64bits(&desc, offsetof(RenderGraphicsPipelineDesc, inputSlots));
  key = XXH3_64bits_withSeed(inputSlots.data(), inputSlots.size() * sizeof(RenderInputSlot), key);
  for (const RenderInputElement& element : inputElements) {
    const uint32_t fields[] = {element.location, uint32_t(element.format), element.slotIndex,
                               element.alignedByteOffset};
    key = XXH3_64bits_withSeed(fields, sizeof(fields), key);
  }
  key = XXH3_64bits_withSeed(&specConstants, 4, key);
  auto& pipeline = pipelines_[key];
  if (!pipeline) {
    const auto start = std::chrono::steady_clock::now();
    pipeline = device_->createGraphicsPipeline(desc);
    ++pipelines_created_;
    ++unsaved_pipelines_;
    pipeline_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  }
  if (!pipeline) {
    ++stats_["draw skipped: pipeline creation"];
    return;
  }

  // Constants.
  // Draws in a row often share them: keep the upload.
  // Seuls les blocs lus par l'un des deux shaders sont compares et envoyes (le reste de l'allocation n'est jamais lu).
  const auto uploadConstants = [&](ConstantUpload& last, const uint8_t* source, uint32_t bank) {
    constexpr uint32_t kBlock = ConstantExtent::kBlock;
    const uint32_t blocks = vs->constants.blocks[bank] | (ps ? ps->constants.blocks[bank] : 0u);
    bool reuse = last.upload == upload_ && !(blocks & ~last.blocks);
    for (uint32_t rest = blocks; reuse && rest; rest &= rest - 1) {
      const uint32_t offset = uint32_t(std::countr_zero(rest)) * kBlock;
      reuse = !std::memcmp(last.source.data() + offset, source + offset, kBlock);
    }
    if (!reuse) {
      const uint64_t size = std::max<uint64_t>(16, std::bit_width(blocks) * kBlock);
      const uint64_t at = Allocate(nullptr, size);
      // DASH_NGPU_POISONCONSTANTS=1 : NaN partout ou rien ne devrait etre lu (une lecture oubliee par l'analyse casse l'image).
      static const bool poison = std::getenv("DASH_NGPU_POISONCONSTANTS") != nullptr;
      if (poison) std::memset(upload_memory_ + at, 0xFF, size);
      last.address = upload_address_ + at;  // adresse, pas decalage : une allocation suivante peut changer de tampon
      last.upload = upload_;  // apres Allocate : un debordement change de tampon
      last.blocks = blocks;
      for (uint32_t rest = blocks; rest; rest &= rest - 1) {
        const uint32_t offset = uint32_t(std::countr_zero(rest)) * kBlock;
        std::memcpy(last.source.data() + offset, source + offset, kBlock);
        CopySwapped32(upload_memory_ + at + offset, source + offset, kBlock);
      }
    }
    return last.address;
  };
  const bool worldDraw = color.scale_x > color.scale && desc.depthEnabled &&
                         !profile_.IsInterface(call.vs_key);
  const uint64_t vsConstants = uploadConstants(vs_constants_, state.data + xenos::device::kVertexConstants, 0);
  const uint64_t psConstants = uploadConstants(ps_constants_, state.data + xenos::device::kPixelConstants, 1);
  shared.booleans = (state.U32(xenos::device::kVertexBoolConstants) & 0xFFFF) |
                    ((state.U32(xenos::device::kPixelBoolConstants) & 0xFFFF) << 16);
  for (uint32_t i = 0; i < 4; ++i) {
    shared.booleanWords[i] = state.U32(xenos::device::kVertexBoolConstants + 4 * i);
    shared.booleanWords[4 + i] = state.U32(xenos::device::kPixelBoolConstants + 4 * i);
  }
  for (uint32_t i = 0; i < 16; ++i) {
    shared.pixelLoops[i] = state.U32(xenos::device::kPixelLoopConstants + 4 * i);
    shared.vertexLoops[i] = state.U32(xenos::device::kVertexLoopConstants + 4 * i);
  }
  shared.alphaThreshold = state.RegF(xenos::reg::RB_ALPHA_REF);
  shared.alphaToMaskOffsets = colorControl >> 24;
  // Echelle de rendu seule, sans la grille MSAA (MsaaGrid) comprise dans color.scale.
  const float grid = MsaaGrid(state);
  shared.pixelScaleX = grid / color.scale_x;
  shared.pixelScaleY = grid / color.scale;
  // Biais d'exposant des cibles (RB_COLOR_INFO bits 20-25), frontal PM4 seul : la resolution des facades D3D ne connait que
  // D3DRESOLVE_EXPONENTBIAS, pas le biais compensateur que D3D met lui-meme dans RB_COPY_DEST_INFO.
  static constexpr uint32_t kColorInfoRegisters[4] = {0x2001, 0x2003, 0x2004, 0x2005};
  for (uint32_t t = 0; t < 4; ++t) {
    const int32_t bias = int32_t(state.Reg(kColorInfoRegisters[t]) << 6) >> 26;
    if (call.honor_vte) shared.colorScale[t] = std::ldexp(1.0f, bias);
    else if (t == 0 && bias) ++stats_["D3D draws with a colour exp bias (not applied)"];
  }
  // Points : PA_SU_POINT_SIZE (0x2280, largeur en bits 16-31) et MINMAX (0x2281), demi-diametres en 12.4.
  const uint32_t pointSize = state.Reg(0x2280), pointMinMax = state.Reg(0x2281);
  shared.pointParameters[0] = pointSize >> 16 ? float(pointSize >> 16) / 8.0f : 1.0f;
  shared.pointParameters[1] = color.scale_x / grid;
  shared.pointParameters[2] = float(pointMinMax & 0xFFFF) / 8.0f;
  shared.pointParameters[3] = pointMinMax >> 16 ? float(pointMinMax >> 16) / 8.0f : 1024.0f;
  shared.primitiveClass = topology == RenderPrimitiveTopology::POINT_LIST ? 1u
      : topology == RenderPrimitiveTopology::LINE_LIST || topology == RenderPrimitiveTopology::LINE_STRIP ? 2u : 0u;
  shared.vertexKillAnd = (state.Reg(0x2204) >> 21) & 1 ? 0u : 1u;
  shared.texelScaleX = render_scale_ * render_wide_;
  shared.texelScaleY = render_scale_;
  if (call.clip_mask) {
    std::memcpy(shared.clipPlanes, call.clip_planes, sizeof shared.clipPlanes);
    ++stats_["draws with oblique user clip planes"];
  }
  // Sommets en coordonnees de fenetre (PA_CL_VTE_CNTL sans echelle ni decalage x/y) : pixels -> NDC dans le VS, centre de pixel
  // D3D9 compris ; le viewport couvre alors la surface (plus bas).
  const uint32_t vteControl = (call.honor_vte || call.window_coords_vte) ? state.Reg(0x2206) : 0x3Fu;
  const bool windowCoords = (vteControl & 0xF) == 0;
  if (windowCoords) {
    const float w = float(color.width) / color.scale_x, h = float(color.height) / color.scale;
    const float centre = (state.Reg(xenos::reg::PA_SU_VTX_CNTL) & 1) ? 0.0f : 0.5f;
    shared.screenMul[0] = 2.0f / w;
    shared.screenMul[1] = -2.0f / h;
    shared.screenAdd[0] = -1.0f + 2.0f * centre / w;
    shared.screenAdd[1] = 1.0f - 2.0f * centre / h;
    ++stats_["draws in window coordinates"];
  }
  // Export memoire : les fenetres ouvertes (ExportWindow) que nomment COHER_DEST_BASE_0..7.
  if (export_count_) {
    uint32_t regions = 0;
    for (uint32_t r = 0x2006; r <= 0x200D; ++r) {
      const uint32_t b = state.Reg(r) & 0x1FFFFFFF;
      // Un COHER_DEST_BASE nomme sa fenetre et les suivantes ouvertes jusqu'a 4 fenetres plus loin (flux de 16 Mio : caches de pages de Trials Fusion).
      for (uint32_t i = 0; b && i < export_count_ && regions < std::size(shared.exportRegions); ++i) {
        if (export_bases_[i] < b || export_bases_[i] >= b + 4 * kExportWindowSize || (export_bases_[i] - b) % kExportWindowSize) continue;
        shared.exportRegions[regions++] = {export_bases_[i], export_bases_[i] + kExportWindowSize, i * kExportWindowSize,
                                           kExportWindowSize * kExportWindows + i * kExportWindowPages * 4};
      }
    }
    // Fenetres qui se recouvrent : le shader prend la premiere qui contient l'adresse ; la plus haute base d'abord, comme ExportedBytes.
    std::sort(shared.exportRegions, shared.exportRegions + regions, [](const auto& a, const auto& b) { return a.start > b.start; });
    if (regions) {
      shared.exportMemory = export_address_;
      exports_pending_ = true;
      if (export_swap_) export_swap_->done.clear();
      ++stats_["draws with memory export windows"];
    }
  }
  const uint64_t sharedConstants = Allocate(&shared, sizeof(shared));
  const uint64_t pushConstants[] = {vsConstants, psConstants,
                                    upload_address_ + sharedConstants};

  // Z_WRITE_ENABLE counts only with Z_ENABLE: the Dashboard's off-screen passes leave the write bit set with the test off and a
  // depth base of 0, which is not a write to EDRAM (taking it for one cleared the first tiles of the main surface: black band).
  // Stencil ecrit seulement si une operation n'est pas KEEP (RB_DEPTHCONTROL bits 11-19 avant, 23-31 arriere si actif) : les dessins
  // de dashnui en mode 5 (stencil ALWAYS/KEEP, z coupe) ne prennent pas les tuiles de la couleur qu'ils relisent ensuite en stencil.
  const bool stencilOps = (depthControl & 0x000FF800u) || ((depthControl & 0x80u) && (depthControl & 0xFF800000u));
  // PM4 path: D3D clears a color target by a rectangle list without color writes, depth at the color's EDRAM base, Z ALWAYS with
  // Z write (Trials HD: HDR 7e3 target, mode 5, 4x MSAA). The color surface is another image here: without this it keeps the last
  // frame, and additive light passes pile up to the half float maximum (black scene).
  const bool clears_color = keep_edram_color_ && call.primitive == 8 && !blend.renderTargetWriteMask && (depthControl & 0x76u) == 0x76u &&
                            (state.Reg(xenos::reg::RB_DEPTH_INFO) & 0xFFF) == (state.Reg(xenos::reg::RB_COLOR_INFO) & 0xFFF);
  TrackEdram(state, color, depth, blend.renderTargetWriteMask != 0,
             (desc.depthEnabled && desc.depthWriteEnabled) || (desc.stencilEnabled && desc.stencilWriteMask && stencilOps),
             ViewportBottom(state), true, clears_color);
  // MRT (frontal PM4) : les tuiles des cibles 1-3 ecrites passent aussi a leur surface. Sans cela une passe suivante dont la cible 0
  // reprend ces tuiles (dashnui : BodyPartClear, cible 0 en 0xC0 = cible 3 du dessin precedent) les croyait a une autre surface et
  // les effacait (centroides perdus).
  if (colorTargets > 1) {
    for (uint32_t t = 1; t < colorTargets; ++t)
      if (desc.renderTargetBlend[t].renderTargetWriteMask) OwnEdram(state, t, *colors[t], ViewportBottom(state));
  }

  // Viewport from the D3D viewport transform (the shaders invert Y).
  // The interface keeps its 16:9 shape, in the middle of a wider picture.
  bool interfaceDraw = profile_.IsInterface(call.vs_key);
  // Except what covers the whole screen, like the dimming behind the pause menu.
  if (interfaceDraw && call.inline_vertices && !inputSlots.empty() && call.count <= 6) {
    const uint32_t stride = guestStrides[0];
    float left = FLT_MAX, right = -FLT_MAX;
    for (uint32_t vertex = 0; stride && vertex < call.count && (vertex + 1) * stride <= call.inline_size; ++vertex) {
      const float x = xenos::LoadBEFloat(call.inline_vertices + vertex * stride);
      left = std::min(left, x);
      right = std::max(right, x);
    }
    if (right - left >= 1200.0f) {
      interfaceDraw = false;
      interface_cover_ = true;
    }
  }
  const float xScale = interfaceDraw ? color.scale : color.scale_x;
  // The spare width beside the 16:9 area. Over the 3D world, the interface's
  // sides follow the screen's sides: the transform in c4 gives the position on a 1280 wide screen.
  // (Menus stay together in the middle: without the world, or after a cover over it.)
  float xOffset = 0.0f;
  if (interfaceDraw && color.scale_x > color.scale) {
    const float spare = (color.scale_x - color.scale) * float(color.width / color.scale_x);
    const uint8_t* transform = state.data + xenos::device::kVertexConstants + 4 * 16;
    float screenX = xenos::LoadBEFloat(transform + 12);
    if (call.inline_vertices && call.inline_size >= 8) {
      screenX += xenos::LoadBEFloat(transform) * xenos::LoadBEFloat(call.inline_vertices) +
                 xenos::LoadBEFloat(transform + 4) * xenos::LoadBEFloat(call.inline_vertices + 4);
    }
    constexpr uint32_t kWorldFrame = 50;
    const bool world = world_draws_last_frame_ >= kWorldFrame && !interface_cover_;
    // The minimap's shader has no such position: it lives in the top right corner.
    const bool minimap = profile_.IsCornerWidget(call.vs_key);
    xOffset = !world ? spare * 0.5f : minimap || screenX > 880.0f ? spare : screenX < 400.0f ? 0.0f : spare * 0.5f;
  }
  world_draws_ += worldDraw;
  const auto vport = [&](uint32_t bit, uint32_t reg, float otherwise) { return (vteControl & bit) ? state.RegF(reg) : otherwise; };
  const float sx = vport(1, xenos::reg::PA_CL_VPORT_XSCALE, 1.0f) * xScale;
  // Direct3D 9 pixel centers (pix_center 0): half a pixel, or every full-screen
  // pass samples between texels and blurs the frame.
  const float half = (state.Reg(xenos::reg::PA_SU_VTX_CNTL) & 1) ? 0.0f : 0.5f;
  const float scaleXy = color.scale;
  const float ox = vport(2, xenos::reg::PA_CL_VPORT_XOFFSET, 0.0f) * xScale + xOffset + half;
  const float sy = vport(4, xenos::reg::PA_CL_VPORT_YSCALE, 1.0f) * scaleXy;
  const float oy = vport(8, xenos::reg::PA_CL_VPORT_YOFFSET, 0.0f) * scaleXy + half;
  const float sz = vport(16, xenos::reg::PA_CL_VPORT_ZSCALE, 1.0f);
  const float oz = vport(32, xenos::reg::PA_CL_VPORT_ZOFFSET, 0.0f);
  RenderViewport viewport = windowCoords ? RenderViewport(0.0f, 0.0f, float(color.width), float(color.height), oz, oz + sz)
                                          : RenderViewport(ox - sx, oy + sy, 2.0f * sx, -2.0f * sy, oz, oz + sz);
  RenderRect scissor(0, 0, int32_t(color.width), int32_t(color.height));
  if (call.has_scissor) {
    scissor.left = std::clamp(int32_t(std::lround(call.scissor[0] * xScale)), 0, int32_t(color.width));
    scissor.top = std::clamp(int32_t(std::lround(call.scissor[1] * scaleXy)), 0, int32_t(color.height));
    scissor.right = std::clamp(int32_t(std::lround(call.scissor[2] * xScale)), scissor.left, int32_t(color.width));
    scissor.bottom = std::clamp(int32_t(std::lround(call.scissor[3] * scaleXy)), scissor.top, int32_t(color.height));
  }
  if (export_retry_) return;   // une texture exportee : redessine apres recopie en memoire invitee
  const float boundViewport[] = {ox, oy, sx, sy, oz, sz, float(color.width), float(color.height),
                                 float(scissor.left), float(scissor.top), float(scissor.right), float(scissor.bottom)};
  if (!has_bound_viewport_ || std::memcmp(bound_viewport_, boundViewport, sizeof(boundViewport))) {
    commands_->setViewports(&viewport, 1);
    commands_->setScissors(&scissor, 1);
    std::memcpy(bound_viewport_, boundViewport, sizeof(boundViewport));
    has_bound_viewport_ = true;
  }

  if (bound_pipeline_ != pipeline.get()) {
    commands_->setPipeline(pipeline.get());
    bound_pipeline_ = pipeline.get();
  }
  // Polygon offset, or coplanar layers (decals, ground) fight in the distance.
  // Enabled per face; the game sets both alike. The offset is in depth units,
  // and a D32F constant unit is 2^-24 at the far depths where this matters. The slope term is per guest pixel: a host pixel of a
  // scaled (or sample grid) surface spans less depth, so the factor grows by the same ratio (else decals and shadows fight above 720p).
  const uint32_t mode = state.Reg(xenos::reg::PA_SU_SC_MODE_CNTL);
  const bool front_offset = mode & (1u << 11), back_offset = mode & (1u << 12);
  if (front_offset || back_offset) {
    const uint32_t base = front_offset ? xenos::reg::PA_SU_POLY_OFFSET_FRONT_SCALE
                                       : xenos::reg::PA_SU_POLY_OFFSET_BACK_SCALE;
    const float bias[2] = {state.RegF(base + 1) * 16777216.0f, state.RegF(base) / 16.0f * std::max(depth.scale, depth.scale_x)};
    if (!has_bound_bias_ || std::memcmp(bound_bias_, bias, sizeof(bias))) {
      commands_->setDepthBias(bias[0], 0.0f, bias[1]);
      std::memcpy(bound_bias_, bias, sizeof(bias));
    }
    has_bound_bias_ = true;
    ++stats_["draws with polygon offset"];
  } else if (!has_bound_bias_ || bound_bias_[0] != 0.0f || bound_bias_[1] != 0.0f) {
    commands_->setDepthBias(0.0f, 0.0f, 0.0f);
    bound_bias_[0] = bound_bias_[1] = 0.0f;
    has_bound_bias_ = true;
  }
  commands_->setGraphicsPushConstants(0, pushConstants);
  // Facteur de melange constant (Xenos 12-15) : couleur RB_BLEND_RED..ALPHA (0x2105-0x2108), etat dynamique du pipeline (plume).
  // Passe de classification de dashnui : moyenne ponderee de 3 images (RB_BLENDCONTROL 0x0D0C0D0C).
  bool blendConstant = false;
  for (uint32_t t = 0; t < desc.renderTargetCount; ++t) {
    const RenderBlendDesc& b = desc.renderTargetBlend[t];
    for (RenderBlend f : {b.srcBlend, b.dstBlend, b.srcBlendAlpha, b.dstBlendAlpha})
      blendConstant |= b.blendEnabled && (f == RenderBlend::BLEND_FACTOR || f == RenderBlend::INV_BLEND_FACTOR ||
                                          f == RenderBlend::CONSTANT_ALPHA || f == RenderBlend::INV_CONSTANT_ALPHA);
  }
  if (blendConstant) {
    const float constants[4] = {state.RegF(0x2105), state.RegF(0x2106), state.RegF(0x2107), state.RegF(0x2108)};
    vkCmdSetBlendConstants(static_cast<VulkanCommandList*>(commands_)->vk, constants);
    ++stats_["draws with a constant blend factor"];
  }
  commands_->setVertexBuffers(0, vertexViews.data(), uint32_t(vertexViews.size()), inputSlots.data());
  // Requete d'occlusion ouverte : la passe de rendu d'abord (debut et fin d'une requete y restent), puis une requete autour du seul dessin.
  const auto counted = [&](auto&& draw) {
    Occlusion& o = occlusion_[frame_];
    const bool count = !occlusion_open_.empty() && o.segments.size() < kOcclusionQueries;
    if (!occlusion_open_.empty() && !count) occlusion_full_ = true;
    auto* list = static_cast<VulkanCommandList*>(commands_);
    const uint32_t index = uint32_t(o.segments.size());
    if (count) {
      list->checkActiveRenderPass();
      vkCmdBeginQuery(list->vk, static_cast<VkQueryPool>(o.pool), index, occlusion_precise_ ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    }
    draw();
    if (count) {
      vkCmdEndQuery(list->vk, static_cast<VkQueryPool>(o.pool), index);
      o.segments.push_back({color.scale_x, color.scale, (state.Reg(xenos::reg::RB_SURFACE_INFO) >> 16) & 3});
    }
    ++draws_emitted_;
  };
  // Vulkan coupe les bandes a 0xFFFF / 0xFFFFFFFF : un autre index de coupure impose de reecrire le tampon. Une bande de quads aussi : le
  // sommet impair en trop de chaque morceau y ferait un triangle.
  const uint32_t indexMask = call.indices_32bit ? 0xFFFFFFFFu : 0xFFFFu;
  const bool restarts = cutFans || (resets && (topology == RenderPrimitiveTopology::LINE_STRIP || topology == RenderPrimitiveTopology::TRIANGLE_STRIP));
  const uint32_t resetIndex = state.Reg(0x2103) & indexMask;
  const bool rewriteRestart = restarts && (resetIndex != indexMask || cutFans || call.primitive == 14);
  // Bande de quads : un sommet impair en trop ne fait pas de quad.
  const uint32_t drawCount = call.primitive == 14 ? call.count & ~1u : call.count;
  if (rects) {
    const uint32_t rectCount = rectTotal;
    std::vector<uint16_t> indices;
    for (uint32_t r = 0; r < rectCount; ++r) {
      const uint16_t v = uint16_t(4 * r);
      for (uint16_t i : {0, 1, 2, 1, 3, 2}) indices.push_back(uint16_t(v + i));
    }
    if (!indices.empty()) {
      const uint64_t at = Allocate(indices.data(), indices.size() * 2, 16);
      RenderIndexBufferView view{upload_->at(at), uint32_t(indices.size() * 2), RenderFormat::R16_UINT};
      commands_->setIndexBuffer(&view);
      counted([&] { commands_->drawIndexedInstanced(uint32_t(indices.size()), 1, 0, 0, 0); });
    }
  } else if (quads || lineLoop || rewriteRestart) {
    // Developpement en indices 32 bits : quads en deux triangles, boucle refermee, index de coupure de l'invite rendu a Vulkan.
    std::vector<uint32_t> guest;
    if (call.indices_size) {
      guest = guestIndices();
    } else {
      guest.resize(call.count);
      for (uint32_t i = 0; i < call.count; ++i) guest[i] = call.start + i;
    }
    const std::vector<uint32_t> indices = xenos::RewriteIndices(call.primitive, guest, resets, resetIndex);
    if (!indices.empty()) {
      const uint64_t at = Allocate(indices.data(), indices.size() * 4, 16);
      RenderIndexBufferView view{upload_->at(at), uint32_t(indices.size() * 4), RenderFormat::R32_UINT};
      commands_->setIndexBuffer(&view);
      counted([&] {
        commands_->drawIndexedInstanced(uint32_t(indices.size()), 1, 0, call.indices_size ? int32_t(call.base_vertex) : 0, 0);
      });
      ++stats_["draws (expanded indices)"];
    }
  } else if (call.indices_size) {
    const RenderFormat indexFormat = call.indices_32bit ? RenderFormat::R32_UINT : RenderFormat::R16_UINT;
    RenderIndexBufferView view;
    if (call.inline_indices) {
      // User memory indices: converted at every draw into the frame's upload buffer.
      convert_buffer_.assign(call.inline_indices, call.inline_indices + call.indices_size);
      xenos::SwapEndian(convert_buffer_.data(), call.indices_size, call.indices_32bit ? 2 : 1);
      const uint64_t at = Allocate(convert_buffer_.data(), call.indices_size, 16);
      view = RenderIndexBufferView{upload_->at(at), call.indices_size, indexFormat};
    } else {
      const uint32_t endian = call.indices_32bit ? 2 : 1;
      const GuestRange range = GetGuestBuffer(call.indices_address, call.indices_size, endian, endian, true, {});
      view = RenderIndexBufferView{RenderBufferReference(range.buffer, range.offset), call.indices_size, indexFormat};
    }
    commands_->setIndexBuffer(&view);
    counted([&] { commands_->drawIndexedInstanced(drawCount, 1, call.start, int32_t(call.base_vertex), 0); });
  } else {
    counted([&] { commands_->drawInstanced(drawCount, 1, call.start, 0); });
  }
  ++stats_["draws"];
}

bool Renderer::ReadResolved(uint32_t address, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
  auto it = resolved_.find(address & 0xFFFFF000);
  if (it == resolved_.end() || (it->second.format != RenderFormat::R8G8B8A8_UNORM &&
                                it->second.format != RenderFormat::R16G16_UNORM)) {
    return false;
  }
  return ReadHostTexture(it->second, rgba, width, height);
}

bool Renderer::ReadResolvedNow(uint32_t address, std::vector<uint8_t>& data, uint32_t& width, uint32_t& height, plume::RenderFormat& format,
                               uint32_t& bytes_per_pixel, float& scale_x, float& scale_y, uint32_t tile_image) {
  auto it = resolved_.find((address & 0xFFFFF000) | tile_image);
  if (it == resolved_.end() || !it->second.texture) return false;
  Texture& texture = it->second;
  width = texture.width;
  height = texture.height;
  format = texture.format;
  scale_x = texture.scale_x;
  scale_y = texture.scale;
  uint32_t bpp = 0;
  switch (format) {
    case RenderFormat::R8_UNORM: bpp = 1; break;
    case RenderFormat::R16_FLOAT: case RenderFormat::R16_UNORM: case RenderFormat::R8G8_UNORM: bpp = 2; break;
    case RenderFormat::R8G8B8A8_UNORM: case RenderFormat::B8G8R8A8_UNORM: case RenderFormat::R16G16_UNORM: case RenderFormat::R16G16_FLOAT:
    case RenderFormat::R32_FLOAT: case RenderFormat::R32_UINT: bpp = 4; break;
    case RenderFormat::R16G16B16A16_FLOAT: case RenderFormat::R16G16B16A16_UNORM: case RenderFormat::R32G32_FLOAT: bpp = 8; break;
    case RenderFormat::R32G32B32A32_FLOAT: bpp = 16; break;
    default: return false;
  }
  bytes_per_pixel = bpp;
  auto readback = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(uint64_t(width) * height * bpp));
  Transition(texture.texture.get(), RenderTextureLayout::COPY_SOURCE);
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {width, height, 1};
  vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanTexture*>(texture.texture.get())->vk,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(readback.get())->vk, 1, &region);
  Transition(texture.texture.get(), RenderTextureLayout::SHADER_READ);
  SubmitAndWait();
  const uint8_t* mapped = static_cast<const uint8_t*>(readback->map());
  data.assign(mapped, mapped + size_t(width) * height * bpp);
  readback->unmap();
  ++stats_["resolve readbacks"];
  return true;
}

void Renderer::DumpStencil(Texture& depth, const char* tag, bool files) {
  const char* dir = getenv("DASH_NGPU_STENCILDUMP");
  if (!dir || !depth.texture) return;
  const uint32_t w = depth.width, h = std::min<uint32_t>(depth.height, 640);
  auto readback = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(uint64_t(w) * h));
  Transition(depth.texture.get(), RenderTextureLayout::COPY_SOURCE);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
  region.imageExtent = {w, h, 1};
  vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanTexture*>(depth.texture.get())->vk,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(readback.get())->vk, 1, &region);
  Transition(depth.texture.get(), RenderTextureLayout::DEPTH_WRITE);
  SubmitAndWait();
  const uint8_t* mapped = static_cast<const uint8_t*>(readback->map());
  std::map<uint32_t, uint64_t> histogram;
  char name[512];
  std::snprintf(name, sizeof name, "%s/stencil_%s_f%llu_img%u.ppm", dir, tag, (unsigned long long)frame_number_, depth.index);
  if (!files) {
    for (size_t i = 0; i < size_t(w) * h; ++i) ++histogram[mapped[i]];
  } else if (FILE* f = std::fopen(name, "wb")) {
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::vector<uint8_t> row(size_t(w) * 3);
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const uint8_t v = mapped[size_t(y) * w + x];
        ++histogram[v];
        uint8_t c[3] = {0, 0, 0};
        switch (v) {
          case 0: break;
          case 1: c[0] = c[1] = c[2] = 255; break;
          case 0x10: c[0] = 255; break;
          case 0x20: c[1] = 255; break;
          case 0x40: c[2] = 255; break;
          case 0x80: c[0] = c[1] = 255; break;
          default: c[0] = c[1] = c[2] = 128; break;
        }
        std::memcpy(&row[size_t(x) * 3], c, 3);
      }
      std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
  }
  readback->unmap();
  std::fprintf(stderr, files ? "[stencildump] %s %ux%u :" : "[stencildump] %.0s%ux%u :", name, w, h);
  for (auto& [v, n] : histogram) std::fprintf(stderr, " %02X=%llu", v, (unsigned long long)n);
  std::fprintf(stderr, "\n");
  if (!files) return;
  // plan de profondeur (D32_FLOAT : 4 octets) : PGM 8 bits (z * 255, sature), stats min/max
  if (depth.format == RenderFormat::D32_FLOAT_S8_UINT) {
    auto rbd = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(uint64_t(w) * h * 4));
    Transition(depth.texture.get(), RenderTextureLayout::COPY_SOURCE);
    VkBufferImageCopy rd{};
    rd.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    rd.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanTexture*>(depth.texture.get())->vk,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(rbd.get())->vk, 1, &rd);
    Transition(depth.texture.get(), RenderTextureLayout::DEPTH_WRITE);
    SubmitAndWait();
    const float* z = static_cast<const float*>(rbd->map());
    std::snprintf(name, sizeof name, "%s/depth_%s_f%llu_img%u.pgm", dir, tag, (unsigned long long)frame_number_, depth.index);
    float zmin = 1e30f, zmax = -1e30f;
    uint64_t zeros = 0;
    if (FILE* f = std::fopen(name, "wb")) {
      std::fprintf(f, "P5\n%u %u\n255\n", w, h);
      std::vector<uint8_t> row(w);
      for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
          const float v = z[size_t(y) * w + x];
          zmin = std::min(zmin, v), zmax = std::max(zmax, v), zeros += v == 0.0f;
          row[x] = uint8_t(std::lround(std::min(1.0f, std::max(0.0f, v)) * 255.0f));
        }
        std::fwrite(row.data(), 1, row.size(), f);
      }
      std::fclose(f);
    }
    rbd->unmap();
    std::fprintf(stderr, "[depthdump] %s min %g max %g zeros %llu\n", name, zmin, zmax, (unsigned long long)zeros);
  } else {
    std::fprintf(stderr, "[depthdump] format %d non gere\n", int(depth.format));
  }
}

bool Renderer::QueueResolvedRead(uint32_t address, QueuedRead& out) {
  auto it = resolved_.find(address & 0xFFFFF000);
  if (it == resolved_.end() || !it->second.texture) return false;
  Texture& texture = it->second;
  uint32_t bpp = 0;
  switch (texture.format) {
    case RenderFormat::R8_UNORM: bpp = 1; break;
    case RenderFormat::R16_FLOAT: case RenderFormat::R16_UNORM: case RenderFormat::R8G8_UNORM: bpp = 2; break;
    case RenderFormat::R8G8B8A8_UNORM: case RenderFormat::B8G8R8A8_UNORM: case RenderFormat::R16G16_UNORM: case RenderFormat::R16G16_FLOAT:
    case RenderFormat::R32_FLOAT: case RenderFormat::R32_UINT: bpp = 4; break;
    case RenderFormat::R16G16B16A16_FLOAT: case RenderFormat::R16G16B16A16_UNORM: case RenderFormat::R32G32_FLOAT: bpp = 8; break;
    case RenderFormat::R32G32B32A32_FLOAT: bpp = 16; break;
    default: return false;
  }
  out.width = texture.width;
  out.height = texture.height;
  out.format = texture.format;
  out.bytes_per_pixel = bpp;
  out.scale_x = texture.scale_x;
  out.scale_y = texture.scale;
  out.size = uint64_t(out.width) * out.height * bpp;
  out.buffer.reset();
  for (auto& [size, buffer] : read_pool_)
    if (size == out.size) {
      out.buffer = std::move(buffer);
      std::swap(size, read_pool_.back().first);
      std::swap(buffer, read_pool_.back().second);
      read_pool_.pop_back();
      break;
    }
  if (!out.buffer) out.buffer = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(out.size));
  Transition(texture.texture.get(), RenderTextureLayout::COPY_SOURCE);
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {out.width, out.height, 1};
  vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanTexture*>(texture.texture.get())->vk,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(out.buffer.get())->vk, 1, &region);
  Transition(texture.texture.get(), RenderTextureLayout::SHADER_READ);
  ++stats_["resolve readbacks (differees)"];
  return true;
}

std::string Renderer::DebugColorStats(const xenos::DeviceState& state, uint32_t target) {
  Texture& texture = GetColorSurface(state, target);
  if (!texture.texture) return "sans texture";
  uint32_t bpp = 0;
  switch (texture.format) {
    case RenderFormat::R8_UNORM: bpp = 1; break;
    case RenderFormat::R16_FLOAT: case RenderFormat::R16_UNORM: case RenderFormat::R8G8_UNORM: bpp = 2; break;
    case RenderFormat::R8G8B8A8_UNORM: case RenderFormat::B8G8R8A8_UNORM: case RenderFormat::R16G16_UNORM: case RenderFormat::R16G16_FLOAT:
    case RenderFormat::R32_FLOAT: case RenderFormat::R32_UINT: bpp = 4; break;
    case RenderFormat::R16G16B16A16_FLOAT: case RenderFormat::R16G16B16A16_UNORM: case RenderFormat::R32G32_FLOAT: bpp = 8; break;
    case RenderFormat::R32G32B32A32_FLOAT: bpp = 16; break;
    default: return "format " + std::to_string(int(texture.format));
  }
  const uint32_t width = texture.width, height = texture.height;
  auto readback = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(uint64_t(width) * height * bpp));
  Transition(texture.texture.get(), RenderTextureLayout::COPY_SOURCE);
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {width, height, 1};
  vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk, static_cast<VulkanTexture*>(texture.texture.get())->vk,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(readback.get())->vk, 1, &region);
  Transition(texture.texture.get(), RenderTextureLayout::COLOR_WRITE);
  SubmitAndWait();
  const uint8_t* m = static_cast<const uint8_t*>(readback->map());
  uint32_t x0 = width, y0 = height, x1 = 0, y1 = 0;
  uint64_t n = 0;
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      const uint8_t* q = m + (size_t(y) * width + x) * bpp;
      bool nz = false;
      for (uint32_t k = 0; k < bpp; ++k) nz |= q[k] != 0;
      if (nz) { ++n; x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y); }
    }
  std::string values;
  if (texture.format == RenderFormat::R16G16B16A16_FLOAT) {  // diagnostic de shader instrumente : histogramme de x, premiers pixels
    auto half = [](uint16_t h) {
      const uint32_t e = (h >> 10) & 0x1F, f = h & 0x3FF;
      const float v = e == 0 ? std::ldexp(float(f), -24) : e == 31 ? INFINITY : std::ldexp(float(f | 0x400), int(e) - 25);
      return (h & 0x8000) ? -v : v;
    };
    std::map<int, uint64_t> histogram;
    int shown = 0;
    for (uint32_t y = 0; y < height && y < 240; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const uint16_t* q = reinterpret_cast<const uint16_t*>(m + (size_t(y) * width + x) * 8);
        if (!(q[0] | q[1] | q[2] | q[3])) continue;
        ++histogram[int(half(q[0]))];
        if (shown++ < 6) {
          char b[96];
          snprintf(b, sizeof b, " (%u,%u : %g %g %g %g)", x, y, half(q[0]), half(q[1]), half(q[2]), half(q[3]));
          values += b;
        }
      }
    values += " ; x :";
    for (const auto& [k, c] : histogram) values += " " + std::to_string(k) + "=" + std::to_string(c);
  }
  if (texture.format == RenderFormat::R8G8B8A8_UNORM) {  // octets : valeurs distinctes les plus frequentes
    std::map<uint32_t, uint64_t> histogram;
    for (uint32_t y = 0; y < height && y < 240; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        uint32_t v;
        std::memcpy(&v, m + (size_t(y) * width + x) * 4, 4);
        ++histogram[v];
      }
    std::vector<std::pair<uint64_t, uint32_t>> top;
    for (const auto& [v, c] : histogram) top.emplace_back(c, v);
    std::sort(top.rbegin(), top.rend());
    values += " ; octets :";
    for (size_t i = 0; i < top.size() && i < 8; ++i) {
      char b[48];
      snprintf(b, sizeof b, " %u,%u,%u,%u=%llu", top[i].second & 0xFF, (top[i].second >> 8) & 0xFF, (top[i].second >> 16) & 0xFF,
               top[i].second >> 24, (unsigned long long)top[i].first);
      values += b;
    }
  }
  readback->unmap();
  char text[160];
  snprintf(text, sizeof text, "cible %u %ux%u format %d : %llu pixels non nuls x %u-%u y %u-%u", target, width, height, int(texture.format),
           (unsigned long long)n, x0, x1, y0, y1);
  return text + values;
}

void Renderer::SubmitAndWait() {
  const auto t0 = std::chrono::steady_clock::now();
  Frame& frame = frames_[frame_];
  commands_->end();
  const RenderCommandList* lists[] = {commands_};
  queue_->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, frame.fence.get());
  queue_->waitForCommandFence(frame.fence.get());
  submit_wait_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  ++submit_waits_;
  // The frame goes on in the same command list: what a render pass had bound has to be bound again.
  commands_->begin();
  ForgetBoundState();
}

void Renderer::ForgetBoundState() {
  draws_since_submit_ = 0;
  current_targets_ = {};
  mrt_bound_ = false;
  main_layout_bound_ = false;
  bound_pipeline_ = nullptr;
  has_bound_viewport_ = has_bound_bias_ = false;
}

void Renderer::SubmitPart(RenderCommandFence* fence) {
  Frame& frame = frames_[frame_];
  commands_->end();
  const RenderCommandList* lists[] = {commands_};
  // La barriere de fin de l'image (EndFrame) couvre tout ce qui a ete soumis avant elle sur la file ; `fence` ne sert qu'aux exports.
  queue_->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, fence);
  if (frame.parts_used == frame.parts.size()) frame.parts.push_back(queue_->createCommandList());
  commands_ = frame.parts[frame.parts_used++].get();
  commands_->begin();
  ForgetBoundState();
  ++stats_["frame parts submitted early"];
}

uint8_t* Renderer::ExportWindow(uint32_t guest_base, bool& fresh) {
  fresh = false;
  guest_base &= 0x1FFFFFFF;
  if (!export_buffer_) {
    // Tas READBACK (memoire cachee) : l'hote relit les fenetres a chaque recopie. En UPLOAD (ecriture combinee, non cachee), la
    // lecture coutait ~70 ms par tampon de dashnui sur l'APU du Deck (mesure 5/12, kinect_skeleton.md CAUSE 11).
    export_buffer_ = device_->createBuffer(
        RenderBufferDesc::ReadbackBuffer(uint64_t(kExportWindowSize + kExportWindowPages * 4) * kExportWindows, RenderBufferFlag::CONSTANT));
    export_memory_ = static_cast<uint8_t*>(export_buffer_->map());  // garde mappe (compteur de VMA sur 8 bits)
    export_address_ = export_buffer_->getDeviceAddress();
  }
  for (uint32_t i = 0; i < export_count_; ++i)
    if (export_bases_[i] == guest_base) return export_memory_ + size_t(i) * kExportWindowSize;
  uint32_t slot = export_count_;
  if (export_count_ == kExportWindows) {
    // Toutes prises (un titre qui realloue ses tampons d'un niveau a l'autre) : la plus ancienne ressert, jamais pendant que le GPU doit encore
    // ecrire dans une fenetre.
    if (exports_pending_) return nullptr;
    slot = export_next_++ % kExportWindows;
  } else {
    ++export_count_;
  }
  export_bases_[slot] = guest_base;
  std::memset(ExportWrittenWords(slot), 0, size_t(kExportWindowPages) * 4);
  fresh = true;
  return export_memory_ + size_t(slot) * kExportWindowSize;
}

const uint8_t* Renderer::ExportedBytes(uint32_t guest_address, uint32_t size) const {
  guest_address &= 0x1FFFFFFF;
  // La fenetre de plus haute base parmi celles qui contiennent la plage : la meme que celle ou le shader a ecrit (voir Draw).
  uint32_t best = export_count_;
  for (uint32_t i = 0; i < export_count_; ++i) {
    if (guest_address >= export_bases_[i] && uint64_t(guest_address) + size <= uint64_t(export_bases_[i]) + kExportWindowSize &&
        (best == export_count_ || export_bases_[i] > export_bases_[best]))
      best = i;
  }
  return best < export_count_ ? export_memory_ + size_t(best) * kExportWindowSize + (guest_address - export_bases_[best]) : nullptr;
}

const uint8_t* Renderer::TakeExportedPage(uint32_t guest_address, uint32_t* window_base) {
  guest_address &= 0x1FFFF000;
  // La fenetre de plus haute base parmi celles que le GPU a ecrites a cette page ; toutes sont remises a zero.
  uint32_t best = export_count_;
  for (uint32_t i = 0; i < export_count_; ++i) {
    const uint32_t offset = guest_address - export_bases_[i];
    if (guest_address < export_bases_[i] || offset >= kExportWindowSize) continue;
    uint32_t& word = ExportWrittenWords(i)[offset >> 12];
    if (!word) continue;
    word = 0;
    if (best == export_count_ || export_bases_[i] > export_bases_[best]) best = i;
  }
  if (best < export_count_ && window_base) *window_base = export_bases_[best];
  return best < export_count_ ? export_memory_ + size_t(best) * kExportWindowSize + (guest_address - export_bases_[best]) : nullptr;
}

void Renderer::FinishExports() {
  SealExports();
  SubmitAndWait();
  ++texture_generation_;  // la memoire exportee est relue comme texture ensuite
  ++stats_["memory export flushes"];
}

void Renderer::SubmitExports() {
  SealExports();
  Frame& frame = frames_[frame_];
  if (frame.export_fences_used == frame.export_fences.size()) frame.export_fences.push_back(device_->createCommandFence());
  SubmitPart(frame.export_fences[frame.export_fences_used++].get());
}

void Renderer::WaitPreviousExports() {
  const Frame& frame = frames_[(frame_ + kFramesInFlight - 1) % kFramesInFlight];
  if (!frame.pending || !frame.export_fences_used) return;
  // La derniere barriere couvre les precedentes. Sans remise a zero : BeginFrame s'en charge quand l'image ressert.
  auto* fence = static_cast<VulkanCommandFence*>(frame.export_fences[frame.export_fences_used - 1].get());
  vkWaitForFences(fence->device->vk, 1, &fence->vk, VK_TRUE, UINT64_MAX);
}

void Renderer::SealExports() {
  // Ecritures des shaders -> lecture par l'hote apres la barriere de fin (hors passe de rendu : barriere vers l'hote interdite dedans).
  static_cast<VulkanCommandList*>(commands_)->endActiveRenderPass();
  VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(static_cast<VulkanCommandList*>(commands_)->vk, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                       0, 1, &barrier, 0, nullptr, 0, nullptr);
  exports_pending_ = false;
}

void Renderer::SetExportLive(const std::vector<ExportLive>& ranges) {
  if (ranges == export_live_) return;
  export_live_ = ranges;
  ++texture_generation_;   // les liaisons de textures memorisees sont a refaire (une texture peut etre dans une plage)
}

bool Renderer::ExportWindowsFull(uint32_t guest_base) const {
  guest_base &= 0x1FFFFFFF;
  for (uint32_t i = 0; i < export_count_; ++i)
    if (export_bases_[i] == guest_base) return false;
  return export_count_ == kExportWindows;
}

bool Renderer::ExportOverlaps(uint32_t address, uint64_t size) const {
  address &= 0x1FFFFFFF;
  for (const ExportLive& r : export_live_)
    if (address < r.to && address + size > r.from) return true;
  return false;
}

uint64_t Renderer::ExportSource(uint32_t address, uint32_t size) {
  address &= 0x1FFFFFFF;
  // Comme le shader : la fenetre de plus haute base.
  const ExportLive* best = nullptr;
  for (const ExportLive& r : export_live_)
    if (address >= r.from && uint64_t(address) + size <= r.to && (!best || r.window_base > best->window_base)) best = &r;
  if (!best) return 0;
  if (export_refresh) export_refresh(best->window_base, address, address + size);
  if (exports_pending_) SealExports();   // ecrits par un dessin de la meme suite
  for (uint32_t i = 0; i < export_count_; ++i)
    if (export_bases_[i] == best->window_base) return export_address_ + uint64_t(i) * kExportWindowSize + (address - best->window_base);
  return 0;
}

void Renderer::ExportUpload(const uint8_t* at, const uint8_t* data, uint32_t size) {
  auto* list = static_cast<VulkanCommandList*>(commands_);
  const uint64_t from = Allocate(data, size, 4);
  if (!export_uploading_) {
    export_uploading_ = true;
    list->endActiveRenderPass();
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(list->vk, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                       VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
  }
  const VkBufferCopy region{from, VkDeviceSize(at - export_memory_), size};
  vkCmdCopyBuffer(list->vk, static_cast<VulkanBuffer*>(upload_)->vk, static_cast<VulkanBuffer*>(export_buffer_.get())->vk, 1, &region);
  if (export_swap_) export_swap_->done.clear();
}

void Renderer::ExportUploadDone() {
  if (!export_uploading_) return;
  export_uploading_ = false;
  VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
  vkCmdPipelineBarrier(static_cast<VulkanCommandList*>(commands_)->vk, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_HOST_BIT,
                       0, 1, &barrier, 0, nullptr, 0, nullptr);
}

Renderer::Swapped Renderer::SwapExported(uint64_t source, uint32_t size, uint32_t endian, uint32_t stride, const std::vector<uint32_t>& ops) {
  if (!export_swap_) export_swap_ = std::make_shared<ExportSwap>();
  ExportSwap& s = *export_swap_;
  if (!s.tried) {
    s.tried = true;
    s.device = static_cast<VulkanDevice*>(device_)->vk;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(k_export_swap_cs);
    mi.pCode = reinterpret_cast<const uint32_t*>(k_export_swap_cs);
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ExportSwap::Params)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pc;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    if (vkCreateShaderModule(s.device, &mi, nullptr, &s.module) == VK_SUCCESS && vkCreatePipelineLayout(s.device, &li, nullptr, &s.layout) == VK_SUCCESS) {
      ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, s.module, "main", nullptr};
      ci.layout = s.layout;
      if (vkCreateComputePipelines(s.device, VK_NULL_HANDLE, 1, &ci, nullptr, &s.pipeline) != VK_SUCCESS) s.pipeline = VK_NULL_HANDLE;
    }
    if (!s.pipeline) fprintf(stderr, "[ngpu] copie d'export sur le GPU indisponible : retour par la memoire invitee\n");
  }
  if (!s.pipeline) return {};
  if (s.used_frame != frame_number_) {
    s.used_frame = frame_number_;
    s.used = 0;
    s.done.clear();
  }
  const auto key = std::make_tuple(source, size, endian, stride, ops);
  if (const auto it = s.done.find(key); it != s.done.end()) return it->second;
  const uint64_t bytes = (uint64_t(size) + 15) & ~15ull;
  if (s.used + bytes > ExportSwap::kSize) return {};
  auto& buffer = s.buffers[frame_];
  if (!buffer)
    buffer = device_->createBuffer(RenderBufferDesc::DefaultBuffer(ExportSwap::kSize, RenderBufferFlag::CONSTANT | RenderBufferFlag::VERTEX));
  const Swapped out{buffer.get(), s.used, buffer->getDeviceAddress() + s.used};
  s.used += bytes;
  auto* list = static_cast<VulkanCommandList*>(commands_);
  list->endActiveRenderPass();
  ExportSwap::Params params{source, out.address, (size + 3) / 4, endian, stride / 4, uint32_t(ops.size()), 0, {}};
  if (!ops.empty()) params.limit = size / stride * params.stride;
  std::copy(ops.begin(), ops.end(), params.ops);
  vkCmdBindPipeline(list->vk, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipeline);
  vkCmdPushConstants(list->vk, s.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof params, &params);
  vkCmdDispatch(list->vk, (params.count + 63) / 64, 1, 1);
  VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(list->vk, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &barrier,
                       0, nullptr, 0, nullptr);
  ++stats_["exported ranges copied on the GPU"];
  s.done.emplace(key, out);
  return out;
}

bool Renderer::ReadCropSource(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
  if (!crop_source_ || crop_source_->format != RenderFormat::R8G8B8A8_UNORM) return false;
  return ReadHostTexture(*crop_source_, rgba, width, height);
}

bool Renderer::ReadHostTexture(Texture& texture, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height, uint32_t level, uint32_t slice) {
  width = std::max(texture.width >> level, 1u);
  height = std::max(texture.height >> level, 1u);
  const uint64_t readback_size = uint64_t(width) * height * RenderFormatSize(texture.format);
  WaitIdle();
  if (!host_readback_ || host_readback_size_ != readback_size) {
    host_readback_ = device_->createBuffer(RenderBufferDesc::ReadbackBuffer(readback_size));
    host_readback_size_ = readback_size;
  }
  auto& readback = host_readback_;
  Frame& frame = frames_[frame_];
  commands_ = frame.commands.get();
  commands_->begin();
  layouts_.erase(texture.texture.get());
  layouts_[texture.texture.get()] = RenderTextureLayout::SHADER_READ;
  Transition(texture.texture.get(), RenderTextureLayout::COPY_SOURCE);
  // plume has no texture-to-buffer copy.
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageSubresource.mipLevel = level;
  region.imageSubresource.baseArrayLayer = texture.dimension == 2 ? 0 : slice;
  region.imageOffset.z = texture.dimension == 2 ? int32_t(slice) : 0;
  region.imageExtent = {width, height, 1};
  vkCmdCopyImageToBuffer(static_cast<VulkanCommandList*>(commands_)->vk,
                         static_cast<VulkanTexture*>(texture.texture.get())->vk,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, static_cast<VulkanBuffer*>(readback.get())->vk,
                         1, &region);
  Transition(texture.texture.get(), RenderTextureLayout::SHADER_READ);
  commands_->end();
  const RenderCommandList* lists[] = {commands_};
  queue_->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, frame.fence.get());
  queue_->waitForCommandFence(frame.fence.get());
  const uint8_t* data = static_cast<const uint8_t*>(readback->map());
  rgba.assign(data, data + readback_size);
  readback->unmap();
  return true;
}

}  // namespace native_gpu
