// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - reprise de Skate1Native (Kurtisone/Skate1Recompiled, GPL-3.0), src/native_gpu/xenos_decode.h,
// commit 81805f51, sans modification de code (en-tete seul). La disposition de l'ombre du peripherique decrite
// plus bas est la disposition CANONIQUE du noyau : la facade d'une version de XDK qui n'a pas cette ombre la
// synthetise (voir docs/ngpu_core.md). Texte d'origine ci-dessous.
// skate1 - native D3D layer: decoding of the Xenos state the game's D3D keeps
// in its device shadow (see docs/ngpu_core.md). Header-only, shared by the
// in-game renderer and tools/native_replay.

#pragma once
#include "parallel.h"

#include <cmath>
#include <cstdint>
#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace xenos {

inline uint32_t LoadBE32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

inline float LoadBEFloat(const uint8_t* p) {
  const uint32_t value = LoadBE32(p);
  float f;
  std::memcpy(&f, &value, 4);
  return f;
}

// Device shadow layout (XDK 2.0.5632 D3D device, guest 0x40002200).
namespace device {
constexpr uint32_t kFetchConstants = 0x480;       // 32 x 6 dwords (texture), = 96 x 2 (vertex)
constexpr uint32_t kVertexConstants = 0x780;      // 256 float4
constexpr uint32_t kPixelConstants = 0x1780;      // 256 float4
constexpr uint32_t kVertexBoolConstants = 0x2780; // 4 dwords
constexpr uint32_t kPixelBoolConstants = 0x2790;  // 4 dwords
constexpr uint32_t kVertexLoopConstants = 0x27A0; // 16 dwords (low byte: iteration count), measured in the 13604 D3D (snapshot of 0x27A0)
constexpr uint32_t kPixelLoopConstants = 0x27E0;  // 16 dwords (i16..i31)
constexpr uint32_t kIndexBuffer = 12428;
constexpr uint32_t kPixelShader = 12684;
constexpr uint32_t kVertexShader = 12688;
}  // namespace device

// Register groups as the draw flush (sub_82CCD390) lays them out: register
// first + k is at device offset + 4k.
struct RegisterGroup {
  uint32_t first;
  uint32_t offset;
  uint32_t count;
};
constexpr RegisterGroup kRegisterGroups[] = {
    {0x2000, 10368, 19}, {0x2100, 10444, 21}, {0x2180, 10528, 5}, {0x2200, 10548, 12},
    {0x2280, 10596, 21}, {0x2300, 10680, 38}, {0x2380, 10832, 32},
};

// Returns the device offset of a register, or 0 if the shadow does not hold it.
[[gnu::always_inline]] constexpr uint32_t RegisterOffset(uint32_t reg) {
  for (const RegisterGroup& group : kRegisterGroups) {
    if (reg >= group.first && reg < group.first + group.count) {
      return group.offset + 4 * (reg - group.first);
    }
  }
  return 0;
}

namespace reg {
constexpr uint32_t RB_SURFACE_INFO = 0x2000;
constexpr uint32_t RB_COLOR_INFO = 0x2001;
constexpr uint32_t RB_DEPTH_INFO = 0x2002;
constexpr uint32_t RB_COLOR_MASK = 0x2104;
constexpr uint32_t RB_ALPHA_REF = 0x210E;
constexpr uint32_t PA_CL_VPORT_XSCALE = 0x210F;
constexpr uint32_t PA_CL_VPORT_XOFFSET = 0x2110;
constexpr uint32_t PA_CL_VPORT_YSCALE = 0x2111;
constexpr uint32_t PA_CL_VPORT_YOFFSET = 0x2112;
constexpr uint32_t PA_CL_VPORT_ZSCALE = 0x2113;
constexpr uint32_t PA_CL_VPORT_ZOFFSET = 0x2114;
constexpr uint32_t PA_SU_VTX_CNTL = 0x2302;
constexpr uint32_t PA_SU_POLY_OFFSET_FRONT_SCALE = 0x2380;
constexpr uint32_t PA_SU_POLY_OFFSET_BACK_SCALE = 0x2382;
constexpr uint32_t RB_DEPTHCONTROL = 0x2200;
constexpr uint32_t RB_BLENDCONTROL0 = 0x2201;
constexpr uint32_t RB_COLORCONTROL = 0x2202;
constexpr uint32_t PA_SU_SC_MODE_CNTL = 0x2205;
constexpr uint32_t PA_CL_VTE_CNTL = 0x2206;
constexpr uint32_t PA_SC_VIZ_QUERY = 0x2293;  // bit 0 survey on, 1-6 id, 7 kill the pixels once depth tested
}  // namespace reg

// A view of a device shadow snapshot (big-endian guest bytes).
struct DeviceState {
  const uint8_t* data;

  uint32_t U32(uint32_t offset) const { return LoadBE32(data + offset); }
  [[gnu::always_inline]] uint32_t Reg(uint32_t r) const { return U32(RegisterOffset(r)); }
  [[gnu::always_inline]] float RegF(uint32_t r) const { return LoadBEFloat(data + RegisterOffset(r)); }
};

// Effective scissor of a draw: D3D keeps the viewport cut by SetScissorRect (when enabled) right behind the 0x2000 group (words 17
// and 18, 15-bit signed x | y << 16) and writes PA_SC_WINDOW_SCISSOR from it; same place in the 8 XDKs checked (2.0.4802..2.0.21256).
// False when it does not cut the viewport (which clips anyway) or was never set. An empty rectangle is a valid answer: nothing shows.
inline bool EffectiveScissor(const DeviceState& state, int32_t (&rect)[4]) {
  const uint32_t tl = state.Reg(0x2011), br = state.Reg(0x2012);
  if (!tl && !br) return false;
  const auto low = [](uint32_t v) { return int32_t(v << 17) >> 17; };
  rect[0] = low(tl), rect[1] = low(tl >> 16), rect[2] = low(br), rect[3] = low(br >> 16);
  if ((state.Reg(reg::PA_CL_VTE_CNTL) & 0xF) != 0xF) return true;  // window coordinates: no viewport to compare with
  const float xs = std::fabs(state.RegF(reg::PA_CL_VPORT_XSCALE)), xo = state.RegF(reg::PA_CL_VPORT_XOFFSET);
  const float ys = std::fabs(state.RegF(reg::PA_CL_VPORT_YSCALE)), yo = state.RegF(reg::PA_CL_VPORT_YOFFSET);
  return float(rect[0]) > xo - xs + 1.0f || float(rect[1]) > yo - ys + 1.0f || float(rect[2]) < xo + xs - 1.0f ||
         float(rect[3]) < yo + ys - 1.0f;
}

// Vertex fetch constant (2 dwords): dword 0 = type | address, dword 1 =
// endian | size in dwords.
struct VertexFetch {
  uint32_t address;  // physical
  uint32_t size;     // bytes
  uint32_t endian;   // 0 none, 1 8in16, 2 8in32, 3 16in32
};

inline VertexFetch DecodeVertexFetch(const DeviceState& state, uint32_t slot) {
  const uint32_t dword0 = state.U32(device::kFetchConstants + 8 * slot);
  const uint32_t dword1 = state.U32(device::kFetchConstants + 8 * slot + 4);
  return {dword0 & 0xFFFFFFFC, (dword1 & 0x03FFFFFC), dword1 & 3};
}

// A vfetch instruction of the microcode (3 big-endian dwords).
struct VertexFetchInstruction {
  bool is_vfetch;
  uint32_t fetch_slot;  // vertex fetch constant 0..95
  uint32_t format;      // VertexFormat
  bool is_signed;
  bool is_integer;      // num_format_all: 0 = fraction (normalized), 1 = integer
  bool is_mini;         // shares the stride and slot of the previous full fetch
  uint32_t stride;      // dwords
  int32_t offset;       // dwords
  int32_t exp_adjust;   // the fetched value is scaled by 2^exp_adjust
  bool no_zero;         // signed_rf_mode_all: signed fractions are (2c + 1) / (2^n - 1)
};

inline VertexFetchInstruction DecodeVertexFetchInstruction(const uint8_t* instruction) {
  const uint32_t w0 = LoadBE32(instruction);
  const uint32_t w1 = LoadBE32(instruction + 4);
  const uint32_t w2 = LoadBE32(instruction + 8);
  VertexFetchInstruction result{};
  result.is_vfetch = (w0 & 0x1F) == 0;
  result.fetch_slot = ((w0 >> 20) & 0x1F) * 3 + ((w0 >> 25) & 3);
  result.is_signed = (w1 >> 12) & 1;
  result.is_integer = (w1 >> 13) & 1;
  result.no_zero = (w1 >> 14) & 1;
  result.format = (w1 >> 16) & 0x3F;
  result.is_mini = (w1 >> 30) & 1;
  result.exp_adjust = int32_t(w1 << 2) >> 26;  // bits 24..29, signed
  result.stride = w2 & 0xFF;
  result.offset = int32_t(w2 << 1) >> 9;  // bits 8..30, sign-extended
  return result;
}

enum VertexFormat : uint32_t {
  k_8_8_8_8 = 6,
  k_2_10_10_10 = 7,
  k_10_11_11 = 16,
  k_11_11_10 = 17,
  k_16_16 = 25,
  k_16_16_16_16 = 26,
  k_16_16_FLOAT = 31,
  k_16_16_16_16_FLOAT = 32,
  k_32 = 33,
  k_32_32 = 34,
  k_32_32_32_32 = 35,
  k_32_FLOAT = 36,
  k_32_32_FLOAT = 37,
  k_32_32_32_32_FLOAT = 38,
  k_32_32_32_FLOAT = 57,
};

// Swaps a buffer of guest data in place to host order for the given endian
// mode; afterwards each 32-bit word holds its components LSB first.
inline void SwapEndian(uint8_t* data, size_t size, uint32_t endian) {
  // Par mots de 64 bits (le detour octet par octet coutait ~1/3 du depavage des textures de dashnui), reste octet par octet.
  size_t i = 0;
  switch (endian) {
    case 1:  // 8in16
      for (; i + 8 <= size; i += 8) {
        uint64_t v;
        std::memcpy(&v, data + i, 8);
        v = ((v & 0x00FF00FF00FF00FFull) << 8) | ((v >> 8) & 0x00FF00FF00FF00FFull);
        std::memcpy(data + i, &v, 8);
      }
      for (; i + 1 < size; i += 2) std::swap(data[i], data[i + 1]);
      break;
    case 2:  // 8in32
      for (; i + 8 <= size; i += 8) {
        uint64_t v;
        std::memcpy(&v, data + i, 8);
        v = __builtin_bswap64(v);
        v = (v << 32) | (v >> 32);
        std::memcpy(data + i, &v, 8);
      }
      for (; i + 3 < size; i += 4) {
        std::swap(data[i], data[i + 3]);
        std::swap(data[i + 1], data[i + 2]);
      }
      break;
    case 3:  // 16in32
      for (; i + 8 <= size; i += 8) {
        uint64_t v;
        std::memcpy(&v, data + i, 8);
        v = ((v & 0x0000FFFF0000FFFFull) << 16) | ((v >> 16) & 0x0000FFFF0000FFFFull);
        std::memcpy(data + i, &v, 8);
      }
      for (; i + 3 < size; i += 4) {
        std::swap(data[i], data[i + 2]);
        std::swap(data[i + 1], data[i + 3]);
      }
      break;
    default:
      break;
  }
}

// Copie avec SwapEndian : une seule passe, sans relire `dst` (memoire d'envoi au GPU, non mise en cache).
inline void CopySwapEndian(uint8_t* dst, const uint8_t* src, size_t size, uint32_t endian) {
  size_t i = 0;
  const auto pairs = [&](auto swap) {
    for (; i + 8 <= size; i += 8) {
      uint64_t v;
      std::memcpy(&v, src + i, 8);
      v = swap(v);
      std::memcpy(dst + i, &v, 8);
    }
  };
  switch (endian) {
    case 0: std::memcpy(dst, src, size); return;
    case 1: pairs([](uint64_t v) { return ((v & 0x00FF00FF00FF00FFull) << 8) | ((v >> 8) & 0x00FF00FF00FF00FFull); }); break;
    case 2: pairs([](uint64_t v) { v = __builtin_bswap64(v); return (v << 32) | (v >> 32); }); break;
    default: break;  // 3 : reste ci-dessous
  }
  if (i == size) return;
  uint8_t rest[256];
  for (; i < size; i += sizeof(rest)) {
    const size_t n = std::min(sizeof(rest), size - i);
    std::memcpy(rest, src + i, n);
    SwapEndian(rest, n, endian);
    std::memcpy(dst + i, rest, n);
  }
}

// Texture fetch constant (6 dwords, xe_gpu_texture_fetch_t in the runtime).
struct TextureFetch {
  bool valid;         // type == texture
  uint32_t format;    // TextureFormat
  uint32_t endian;
  bool tiled;
  uint32_t pitch;     // texels
  uint32_t address;   // physical, base level
  uint32_t dimension; // 0 1D, 1 2D, 2 3D, 3 cube
  uint32_t width, height, depth;
  uint32_t swizzle;   // 4 x 3 bits: 0-3 component, 4 zero, 5 one
  uint32_t clamp[3];  // ClampMode
  uint32_t mag_filter, min_filter, mip_filter, aniso_filter;
  float lod_bias;
  uint32_t border_color;  // 0 noir transparent, 1 blanc, 2-3 noirs YUV (modes de bordure)
  bool is_signed;     // every component the swizzle reads is signed
  uint32_t signs;     // TextureSign par composante memoire (2 bits chacune) : 0 non signe, 1 signe, 2 non signe biaise, 3 gamma
  bool is_integer;    // num_format (dword 3 bit 0) : 1 = valeurs entieres brutes, pas normalisees
  int32_t exp_adjust; // dword 3 bits 13-18 (signe) : valeur lue multipliee par 2^exp_adjust
  uint32_t mip_address;  // physical, levels >= 1 (0 = none)
  uint32_t mip_min_level, mip_max_level;
  bool packed_mips;   // levels of 16 texels or less share one tile
  bool stacked;       // 2D empilee (tableau, mot 1 bit 10) : `depth` couches 2D pavees, lues par tfetch3D (dashnui : centroides)
};

// Shader components (bit 0 = x) taken from memory by the fetch constant's swizzle (sources 4 to 7 are constants).
inline uint32_t ReadComponents(uint32_t swizzle) {
  uint32_t components = 0;
  for (uint32_t c = 0; c < 4; ++c)
    if (((swizzle >> (3 * c)) & 7) < 4) components |= 1u << c;
  return components;
}

// Shader components whose memory component has this TextureSign, once swizzled.
inline uint32_t SignComponents(const TextureFetch& t, uint32_t sign) {
  uint32_t components = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t source = (t.swizzle >> (3 * c)) & 7;
    if (source < 4 && ((t.signs >> (2 * source)) & 3) == sign) components |= 1u << c;
  }
  return components;
}
// Composantes lues qui viennent des composantes memoire x, y ou z (la couleur : l'alpha n'a pas de courbe gamma).
inline uint32_t ColorComponents(const TextureFetch& t) {
  uint32_t components = 0;
  for (uint32_t c = 0; c < 4; ++c)
    if (((t.swizzle >> (3 * c)) & 7) < 3) components |= 1u << c;
  return components;
}

inline TextureFetch DecodeTextureWords(const uint32_t (&d)[6]) {
  TextureFetch t{};
  t.valid = (d[0] & 3) == 2;
  t.signs = (d[0] >> 2) & 0xFF;
  t.clamp[0] = (d[0] >> 10) & 7;
  t.clamp[1] = (d[0] >> 13) & 7;
  t.clamp[2] = (d[0] >> 16) & 7;
  t.pitch = ((d[0] >> 22) & 0x1FF) << 5;
  t.tiled = d[0] >> 31;
  t.format = d[1] & 0x3F;
  t.endian = (d[1] >> 6) & 3;
  t.address = d[1] & 0xFFFFF000;
  t.dimension = (d[5] >> 9) & 3;
  if (t.dimension == 0) {
    // 1D : largeur sur 24 bits, une seule rangée, toujours linéaire (size_1d du runtime).
    t.width = (d[2] & 0xFFFFFF) + 1;
    t.height = 1;
    t.depth = 1;
  } else if (t.dimension == 2) {
    t.width = (d[2] & 0x7FF) + 1;
    t.height = ((d[2] >> 11) & 0x7FF) + 1;
    t.depth = ((d[2] >> 22) & 0x3FF) + 1;
  } else {
    t.width = (d[2] & 0x1FFF) + 1;
    t.height = ((d[2] >> 13) & 0x1FFF) + 1;
    t.depth = t.dimension == 3 ? 6 : 1;
    t.stacked = t.dimension == 1 && ((d[1] >> 10) & 1);
    if (t.stacked) t.depth = ((d[2] >> 26) & 0x3F) + 1;  // size_stack : 13 + 13 + 6 bits
  }
  t.swizzle = (d[3] >> 1) & 0xFFF;
  // Components never read do not count: two-component formats (V8U8, signed DXN) declare z and w unsigned.
  t.is_signed = t.signs == 0x55 || (SignComponents(t, 1) && SignComponents(t, 1) == ReadComponents(t.swizzle));
  t.is_integer = d[3] & 1;
  t.exp_adjust = int32_t(d[3] << 13) >> 26;
  t.mag_filter = (d[3] >> 19) & 3;
  t.min_filter = (d[3] >> 21) & 3;
  t.mip_filter = (d[3] >> 23) & 3;
  t.aniso_filter = (d[3] >> 25) & 7;
  t.lod_bias = float(int32_t(d[4] << 10) >> 22) / 32.0f;
  t.mip_min_level = (d[4] >> 2) & 0xF;
  t.mip_max_level = (d[4] >> 6) & 0xF;
  t.packed_mips = t.dimension != 0 && ((d[5] >> 11) & 1);  // pas de queue de mips empaquetée en 1D
  t.mip_address = d[5] & 0xFFFFF000;
  t.border_color = d[5] & 3;
  return t;
}

inline TextureFetch DecodeTextureFetch(const DeviceState& state, uint32_t slot) {
  uint32_t d[6];
  for (uint32_t i = 0; i < 6; ++i) d[i] = state.U32(device::kFetchConstants + 24 * slot + 4 * i);
  return DecodeTextureWords(d);
}

enum TextureFormat : uint32_t {
  kTex_8 = 2,
  kTex_6_5_5 = 5,               // etendu en RGBA8, W = Z
  kTex_8_A = 8,                 // memes octets que k_8
  kTex_8_B = 9,                 // idem (? aucune reference : l'oracle ne le lit pas)
  kTex_Cr_Y1_Cb_Y0_REP = 11,    // 4:2:2, bloc 2x1 -> RGBA8 (Cr, Y, Cb, Cb)
  kTex_Y1_Cr_Y0_Cb_REP = 12,
  kTex_8_8_8_8_A = 14,          // ? memes octets que k_8_8_8_8
  kTex_10_11_11 = 16,           // etendu en RGBA16 (UNORM ou SNORM), W = Z
  kTex_11_11_10 = 17,
  kTex_24_8 = 22,               // profondeur -> R32F (stencil non lu)
  kTex_24_8_FLOAT = 23,         // profondeur 20e4 -> R32F
  kTex_16_EXPAND = 27,          // memes octets que les formats FLOAT (hotes du runtime identiques)
  kTex_16_16_EXPAND = 28,
  kTex_16_16_16_16_EXPAND = 29,
  kTex_32 = 33,                 // entiers 32 bits : convertis en flottants (TextureScaling)
  kTex_32_32 = 34,
  kTex_32_32_32_32 = 35,
  kTex_10_11_11_AS_16 = 55,
  kTex_11_11_10_AS_16 = 56,
  kTex_32_32_32_FLOAT = 57,     // 12 octets, lineaire seulement -> RGBA32F, W = Z
  kTex_CTX1 = 60,               // normales : deux extremites 8:8 et indices 2 bits -> RG8
  kTex_1_5_5_5 = 3,            // A1 R5 G5 B5 (bit 15 = alpha) sur 16 bits, etendu en RGBA8 au chargement (Expand1555)
  kTex_8_8_8_8 = 6,
  kTex_8_8 = 10,
  kTex_DXT1 = 18,
  kTex_DXT2_3 = 19,
  kTex_DXT4_5 = 20,
  kTex_16 = 24,
  kTex_16_16 = 25,
  kTex_16_16_16_16 = 26,
  kTex_16_FLOAT = 30,
  kTex_16_16_FLOAT = 31,
  kTex_16_16_16_16_FLOAT = 32,
  kTex_32_FLOAT = 36,
  kTex_32_32_FLOAT = 37,
  kTex_32_32_32_32_FLOAT = 38,  // couleurs par os lues par les vertex shaders (avatars de Kinect Adventures!)
  kTex_DXT5A = 59,             // un canal, bloc 4x4 de 8 octets (alpha de DXT4_5) : polices de Trials Fusion
  kTex_DXT3A_AS_1_1_1_1 = 61,  // blocs DXT3A (4 bits par texel), chaque bit une composante de 1 bit
  // Formats tasses : la 1re composante (X) est dans les bits de poids faible (runtime/src/graphics/vulkan/texture_cache.cpp).
  kTex_5_6_5 = 4,               // etendu en RGBA8 (ExpandPacked), W = Z
  kTex_2_10_10_10 = 7,          // etendu en RGBA16 (UNORM ou SNORM)
  kTex_4_4_4_4 = 15,            // etendu en RGBA8
  kTex_DXN = 49,                // BC5 (cartes de normales), Z = W = Y
  kTex_8_8_8_8_AS_16 = 50,      // _AS_16_16_16_16 : memes octets que le format de base, seule la precision du filtrage change
  kTex_DXT1_AS_16 = 51,
  kTex_DXT2_3_AS_16 = 52,
  kTex_DXT4_5_AS_16 = 53,
  kTex_2_10_10_10_AS_16 = 54,
  kTex_DXT3A = 58,              // blocs de 8 octets, 4 bits par texel, etendu en RGBA8 (X = Y = Z = W)
};

inline uint32_t BaseTextureFormat(uint32_t format) {
  switch (format) {
    case kTex_8_8_8_8_AS_16: return kTex_8_8_8_8;
    case kTex_DXT1_AS_16: return kTex_DXT1;
    case kTex_DXT2_3_AS_16: return kTex_DXT2_3;
    case kTex_DXT4_5_AS_16: return kTex_DXT4_5;
    case kTex_2_10_10_10_AS_16: return kTex_2_10_10_10;
    case kTex_10_11_11_AS_16: return kTex_10_11_11;
    case kTex_11_11_10_AS_16: return kTex_11_11_10;
    case kTex_8_A: case kTex_8_B: return kTex_8;
    case kTex_8_8_8_8_A: return kTex_8_8_8_8;
    case kTex_16_EXPAND: return kTex_16_FLOAT;
    case kTex_16_16_EXPAND: return kTex_16_16_FLOAT;
    case kTex_16_16_16_16_EXPAND: return kTex_16_16_16_16_FLOAT;
    default: return format;
  }
}

// Bytes of an 8-bit texel (bit 0 = x) stored offset by 128 for the host: the signed components of a texture that also has unsigned ones,
// which no host format has. The shader takes the offset back (xeGammaToLinear).
inline uint32_t OffsetSignedBytes(const TextureFetch& t) {
  if (t.is_signed || t.is_integer || t.exp_adjust || (BaseTextureFormat(t.format) != kTex_8_8_8_8 && BaseTextureFormat(t.format) != kTex_8_8)) return 0;
  uint32_t bytes = 0;
  for (uint32_t c = 0; c < (BaseTextureFormat(t.format) == kTex_8_8_8_8 ? 4u : 2u); ++c)
    if (((t.signs >> (2 * c)) & 3) == 1) bytes |= 1u << c;
  return bytes;
}

inline void OffsetBytes(uint8_t* data, size_t size, uint32_t texel_bytes, uint32_t bytes) {
  uint8_t mask[4];
  for (uint32_t i = 0; i < 4; ++i) mask[i] = (bytes >> (i % texel_bytes)) & 1 ? 0x80 : 0;
  for (size_t i = 0; i < size; ++i) data[i] ^= mask[i & 3];
}

// Permutation d'une fetch constant pour un hote a `components` composantes : celles qui manquent repetent la derniere (Xenos).
inline uint32_t ReplicateSwizzle(uint32_t swizzle, uint32_t components) {
  uint32_t out = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    uint32_t select = (swizzle >> (3 * c)) & 7;
    if (select < 4 && select >= components) select = components - 1;
    out |= select << (3 * c);
  }
  return out;
}

// Block size (texels) and bytes per block of a texture format, 0 bytes if
// unsupported.
struct TextureBlock {
  uint32_t size;  // largeur en texels
  uint32_t bytes;
  uint32_t rows = 0;  // hauteur en texels si elle differe de la largeur (4:2:2 : 2x1)
  uint32_t height() const { return rows ? rows : size; }
};

inline TextureBlock GetTextureBlock(uint32_t format) {
  switch (BaseTextureFormat(format)) {
    case kTex_8: return {1, 1};
    case kTex_8_8: case kTex_16: case kTex_16_FLOAT: case kTex_1_5_5_5: case kTex_5_6_5: case kTex_6_5_5:
    case kTex_4_4_4_4: return {1, 2};
    case kTex_8_8_8_8: case kTex_16_16: case kTex_16_16_FLOAT: case kTex_32: case kTex_32_FLOAT: case kTex_2_10_10_10:
    case kTex_10_11_11: case kTex_11_11_10: case kTex_24_8: case kTex_24_8_FLOAT: return {1, 4};
    case kTex_16_16_16_16: case kTex_16_16_16_16_FLOAT: case kTex_32_32: case kTex_32_32_FLOAT: return {1, 8};
    case kTex_32_32_32_FLOAT: return {1, 12};
    case kTex_32_32_32_32: case kTex_32_32_32_32_FLOAT: return {1, 16};
    case kTex_Cr_Y1_Cb_Y0_REP: case kTex_Y1_Cr_Y0_Cb_REP: return {2, 4, 1};
    case kTex_DXT1: case kTex_DXT5A: case kTex_DXT3A_AS_1_1_1_1: case kTex_DXT3A: case kTex_CTX1: return {4, 8};
    case kTex_DXT2_3: case kTex_DXT4_5: case kTex_DXN: return {4, 16};
    default: return {1, 0};  // 1 bit, MPEG, entrelaces, formats EDRAM : aucun
  }
}

// Composantes stockees : un hote a une ou deux composantes repete la derniere, comme la console (ReplicateSwizzle).
inline uint32_t HostComponents(uint32_t format) {
  switch (BaseTextureFormat(format)) {
    case kTex_8: case kTex_16: case kTex_16_FLOAT: case kTex_32: case kTex_32_FLOAT: case kTex_DXT5A: case kTex_24_8:
    case kTex_24_8_FLOAT: return 1;
    case kTex_8_8: case kTex_16_16: case kTex_16_16_FLOAT: case kTex_32_32: case kTex_32_32_FLOAT: case kTex_DXN:
    case kTex_CTX1: return 2;
    default: return 4;
  }
}

// Offset of block (x, y) in a tiled 2D surface (pitch in blocks), from the
// runtime's texture util (Xenia, after UModel).
inline int32_t TiledOffset2D(int32_t x, int32_t y, uint32_t pitch, uint32_t bytes_per_block_log2) {
  pitch = (pitch + 31) & ~31u;
  const int32_t macro = ((x >> 5) + (y >> 5) * int32_t(pitch >> 5)) << (bytes_per_block_log2 + 7);
  const int32_t micro = ((x & 7) + ((y & 0xE) << 2)) << bytes_per_block_log2;
  const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

// Blocs contigus en memoire pavee a partir d'un x multiple de cette valeur (meme y) : 16 octets (2 blocs de 8, 4 de 4, 8 de 2),
// 8 blocs d'un octet, 1 bloc de 16. Verifie contre TiledOffset2D (tools/tests/test_untile.py).
inline uint32_t TiledRun(uint32_t bytes_per_block_log2) { return bytes_per_block_log2 >= 4 ? 1u : bytes_per_block_log2 == 0 ? 8u : 16u >> bytes_per_block_log2; }

// Bytes of guest memory a texture's base level spans (tiled slices padded to
// 32x32-block tiles and 4 KB), for write watching.
inline uint32_t TextureByteSize(const TextureFetch& t) {
  const TextureBlock block = GetTextureBlock(t.format);
  const uint32_t bytes = block.bytes ? block.bytes : 4;
  const uint32_t pitch_blocks = (std::max(t.pitch, t.width) + block.size - 1) / block.size;
  const uint32_t blocks_y = (t.height + block.height() - 1) / block.height();
  const uint32_t rows = t.dimension == 0 ? 1 : ((blocks_y + 31) & ~31u);  // 1D : une rangée, sans pavage
  const uint32_t slice = (((pitch_blocks + 31) & ~31u) * rows * bytes + 4095) & ~4095u;
  const uint32_t slices = t.dimension == 2 ? ((t.depth + 3) & ~3u) : t.depth;
  return slice * std::max(slices, 1u);
}

inline uint32_t Log2Ceil(uint32_t v) {
  uint32_t r = 0;
  while ((1u << r) < v) ++r;
  return r;
}
inline uint32_t NextPow2(uint32_t v) { return 1u << Log2Ceil(v); }

// Where one mip level of a 2D or cube texture is in guest memory (the runtime's
// GetGuestTextureLayout and GetPackedMipOffset, from Xenia).
struct MipLevel {
  uint32_t address;       // physical address of the level (or of its packed tail)
  uint32_t pitch_blocks;  // row pitch in blocks
  uint32_t slice_bytes;   // stride between cube faces
  uint32_t x_blocks, y_blocks;  // offset inside a packed tail
  uint32_t width, height;
};

// Offset of packed level `mip` in its tail, in blocks.
inline void PackedMipOffset(uint32_t width, uint32_t height, uint32_t block_size, uint32_t mip,
                            uint32_t& x_blocks, uint32_t& y_blocks, uint32_t block_height = 0) {
  const uint32_t log2_width = Log2Ceil(width), log2_height = Log2Ceil(height);
  const uint32_t log2_size = std::min(log2_width, log2_height);
  const uint32_t packed_base = log2_size > 4 ? log2_size - 4 : 0;
  const uint32_t packed = mip - packed_base;
  x_blocks = y_blocks = 0;
  if (packed < 3) {
    (log2_width > log2_height ? y_blocks : x_blocks) = 16 >> packed;
  } else {
    if (log2_width > log2_height) {
      x_blocks = (1u << (log2_width - packed_base)) >> (packed - 2);
    } else {
      y_blocks = (1u << (log2_height - packed_base)) >> (packed - 2);
    }
  }
  x_blocks /= block_size;
  y_blocks /= block_height ? block_height : block_size;
}

// The levels the host texture gets (base first), empty if unsupported.
inline std::vector<MipLevel> GetMipLevels(const TextureFetch& t) {
  std::vector<MipLevel> levels;
  const TextureBlock block = GetTextureBlock(t.format);
  if (!block.bytes || (block.bytes == 12 && t.tiled)) return levels;  // le pavage veut une puissance de 2
  const uint32_t max_for_size = Log2Ceil(std::max(t.width, t.height) + 1) - 1;
  uint32_t max_level = t.mip_address && block.bytes != 12 ? std::min(t.mip_max_level, max_for_size) : 0;
  const uint32_t packed_level =
      t.packed_mips ? (Log2Ceil(std::min(t.width, t.height)) > 4 ? Log2Ceil(std::min(t.width, t.height)) - 4 : 0)
                    : UINT32_MAX;
  auto align = [](uint32_t v, uint32_t a) { return (v + a - 1) / a * a; };
  for (uint32_t level = 0; level <= max_level; ++level) {
    MipLevel m{};
    m.width = std::max(t.width >> level, 1u);
    m.height = std::max(t.height >> level, 1u);
    // Levels from the packed one on live in its tail.
    const uint32_t stored = std::min(level, packed_level);
    uint32_t pitch_texels, rows_texels;
    if (stored == 0) {
      pitch_texels = std::max(t.pitch, t.width);
      rows_texels = t.height;
    } else {
      pitch_texels = std::max(NextPow2(t.width) >> stored, 1u);
      rows_texels = std::max(NextPow2(t.height) >> stored, 1u);
    }
    m.pitch_blocks = align(align(pitch_texels, block.size) / block.size, 32);
    uint32_t row_bytes = m.pitch_blocks * block.bytes;
    if (!t.tiled && stored != 0) row_bytes = align(row_bytes, 256);
    if (!t.tiled) m.pitch_blocks = row_bytes / block.bytes;
    // Les rangées sont comptées par tuiles de 32, sauf en 1D (une rangée, GetGuestTextureLayout du runtime).
    const uint32_t rows = t.dimension == 0 ? 1 : align(align(rows_texels, block.height()) / block.height(), 32);
    m.slice_bytes = align(row_bytes * rows, 4096);
    if (stored == 0) {
      m.address = t.address;
    } else {
      // Mips follow one another from the mip address, each face by face.
      uint32_t offset = 0;
      for (uint32_t l = 1; l < stored; ++l) {
        const uint32_t p = align(align(std::max(NextPow2(t.width) >> l, 1u), block.size) / block.size, 32);
        uint32_t rb = p * block.bytes;
        if (!t.tiled) rb = align(rb, 256);
        const uint32_t r =
            t.dimension == 0 ? 1 : align(align(std::max(NextPow2(t.height) >> l, 1u), block.height()) / block.height(), 32);
        offset += align(rb * r, 4096) * (t.dimension == 3 ? 6 : 1);
      }
      m.address = t.mip_address + offset;
    }
    if (level >= packed_level) {
      PackedMipOffset(t.width, t.height, block.size, level, m.x_blocks, m.y_blocks, block.height());
    }
    levels.push_back(m);
  }
  return levels;
}

// Copies one level of slice `slice` into a linear host layout, in host byte
// order. Returns the row pitch in bytes.
inline uint32_t UntileLevel(const uint8_t* physical, const TextureFetch& t, const MipLevel& m,
                            uint32_t slice, uint8_t* out) {
  const TextureBlock block = GetTextureBlock(t.format);
  uint32_t log2 = 0;
  while ((1u << log2) < block.bytes) ++log2;
  const uint32_t blocks_x = (m.width + block.size - 1) / block.size;
  const uint32_t blocks_y = (m.height + block.height() - 1) / block.height();
  const uint32_t row_bytes = blocks_x * block.bytes;
  const uint8_t* src = physical + (m.address & 0x1FFFFFFF) + size_t(slice) * m.slice_bytes;
  // Plages contigues (TiledRun) quand le decalage de la queue de mips les garde alignees ; rangees lineaires d'un seul tenant.
  const uint32_t run = t.tiled && m.x_blocks % TiledRun(log2) == 0 ? TiledRun(log2) : 1u;
  // Rangées réparties entre les fils (tranches d'au moins 32 Kio) ; l'ordre des octets est rétabli par tranche si une rangée
  // est un nombre entier de mots de 32 bits, sinon sur le tout à la fin (même résultat).
  const bool swap_rows = row_bytes % 4 == 0;
  ngpu_core::ParallelRows(blocks_y, 32768u / std::max(row_bytes, 1u) + 1, [&](uint32_t y0, uint32_t y1) {
  for (uint32_t y = y0; y < y1; ++y) {
    uint8_t* row = out + size_t(y) * row_bytes;
    const uint32_t sy = y + m.y_blocks;
    if (!t.tiled) {
      std::memcpy(row, src + size_t(sy) * m.pitch_blocks * block.bytes + size_t(m.x_blocks) * block.bytes, row_bytes);
      continue;
    }
    uint32_t x = 0;
    for (; x + run <= blocks_x; x += run)
      std::memcpy(row + x * block.bytes, src + TiledOffset2D(int32_t(x + m.x_blocks), int32_t(sy), m.pitch_blocks, log2), size_t(run) << log2);
    for (; x < blocks_x; ++x)
      std::memcpy(row + x * block.bytes, src + TiledOffset2D(int32_t(x + m.x_blocks), int32_t(sy), m.pitch_blocks, log2), block.bytes);
  }
  if (swap_rows) SwapEndian(out + size_t(y0) * row_bytes, size_t(row_bytes) * (y1 - y0), t.endian);
  });
  if (!swap_rows) SwapEndian(out, size_t(row_bytes) * blocks_y, t.endian);
  return row_bytes;
}

// k_DXT3A_AS_1_1_1_1 : blocs de 4x4 texels de 8 octets (alpha DXT3, petit-boutiste après
// SwapEndian, texel (x, y) aux bits 4 * (4y + x)) dont chaque bit est une composante :
// bit 3 rouge, bit 2 vert, bit 1 bleu, bit 0 alpha (ordre du runtime, XeDXT3AAs1111TwoBlocksRowToBGRA4).
// Décompresse `blocks_x` x `blocks_y` blocs en texels R8G8B8A8 (0 ou 255), rangées de
// `blocks_x * 4` texels.
// `red_low` : ordre inverse (bit 0 rouge ... bit 3 alpha), celui des masques que dashnui ecrit par copie : son vertex shader de
// classification les relit en 16_16_16_16 entiers et teste le bit 0 de chaque quartet, sa foret les relit en x + 2y + 4z + 8w.
inline void ExpandDXT3AAs1111(const uint8_t* blocks, uint32_t blocks_x, uint32_t blocks_y, uint8_t* out, bool red_low = false) {
  const size_t row_texels = size_t(blocks_x) * 4;
  for (uint32_t by = 0; by < blocks_y; ++by) {
    for (uint32_t bx = 0; bx < blocks_x; ++bx) {
      const uint8_t* b = blocks + (size_t(by) * blocks_x + bx) * 8;
      uint64_t bits = 0;
      for (int i = 7; i >= 0; --i) bits = bits << 8 | b[i];
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t nibble = uint32_t(bits >> (4 * i)) & 0xF;
        uint8_t* texel = out + ((size_t(by) * 4 + i / 4) * row_texels + size_t(bx) * 4 + i % 4) * 4;
        for (uint32_t c = 0; c < 4; ++c) texel[c] = (nibble & (red_low ? 1u << c : 8u >> c)) ? 255 : 0;
      }
    }
  }
}

// Octets par texel hote des formats etendus par ExpandPacked (0 : le format n'en est pas).
inline uint32_t PackedTexelBytes(uint32_t format) {
  switch (BaseTextureFormat(format)) {
    case kTex_CTX1: return 2;
    case kTex_5_6_5: case kTex_6_5_5: case kTex_4_4_4_4: case kTex_DXT3A: case kTex_Cr_Y1_Cb_Y0_REP: case kTex_Y1_Cr_Y0_Cb_REP:
    case kTex_24_8: case kTex_24_8_FLOAT: return 4;
    case kTex_2_10_10_10: case kTex_10_11_11: case kTex_11_11_10: return 8;
    case kTex_32_32_32_FLOAT: return 16;
    default: return 0;
  }
}

// Champ de `bits` bits -> UNORM 16 (bits hauts repliques) ou SNORM 16 (-max et en dessous -> -1).
inline uint16_t FieldTo16(uint32_t field, uint32_t bits, bool is_signed) {
  if (is_signed) {
    const int32_t max = (1 << (bits - 1)) - 1;
    const int32_t s = std::max(int32_t(field << (32 - bits)) >> (32 - bits), -max);
    return uint16_t(int16_t(s * 32767 / max));
  }
  return uint16_t(field << (16 - bits) | field >> (2 * bits - 16));
}

// Profondeur 20e4 (24 bits) -> flottant (xenos::Float20e4To32 du runtime).
inline float Depth20e4(uint32_t f24) {
  uint32_t mantissa = f24 & 0xFFFFF, exponent = (f24 >> 20) & 0xF;
  if (!exponent) {
    if (!mantissa) return 0.0f;
    exponent = 1;
    while (!(mantissa & 0x100000)) mantissa <<= 1, --exponent;
    mantissa &= 0xFFFFF;
  }
  const uint32_t bits = ((exponent + 112) << 23) | (mantissa << 3);
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}

// `blocks_x` x `blocks_y` blocs en ordre hote -> texels hotes, rangees de blocks_x * (largeur de bloc) texels.
inline void ExpandPacked(uint32_t format, bool is_signed, const uint8_t* in, uint32_t blocks_x, uint32_t blocks_y, uint8_t* out) {
  const uint32_t base = BaseTextureFormat(format);
  const size_t blocks = size_t(blocks_x) * blocks_y;
  if (base == kTex_DXT3A) {
    const size_t row_texels = size_t(blocks_x) * 4;
    for (size_t k = 0; k < blocks; ++k)
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t nibble = (in[8 * k + i / 2] >> (4 * (i & 1))) & 0xF;
        uint8_t* texel = out + ((k / blocks_x * 4 + i / 4) * row_texels + k % blocks_x * 4 + i % 4) * 4;
        std::memset(texel, int(nibble * 17), 4);
      }
  } else if (base == kTex_2_10_10_10) {
    for (size_t i = 0; i < blocks; ++i) {
      uint32_t v;
      std::memcpy(&v, in + 4 * i, 4);
      uint16_t texel[4];
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t bits = c < 3 ? 10 : 2, field = (v >> (10 * c)) & ((1u << bits) - 1);
        if (is_signed) {
          const int32_t max = (1 << (bits - 1)) - 1;
          const int32_t s = std::max(int32_t(field << (32 - bits)) >> (32 - bits), -max);
          texel[c] = uint16_t(int16_t(s * 32767 / max));
        } else {
          texel[c] = uint16_t(c < 3 ? field << 6 | field >> 4 : field * 0x5555);
        }
      }
      std::memcpy(out + 8 * i, texel, 8);
    }
  } else if (base == kTex_10_11_11 || base == kTex_11_11_10) {
    const uint32_t x_bits = base == kTex_10_11_11 ? 11 : 10, z_bits = base == kTex_10_11_11 ? 10 : 11;
    for (size_t i = 0; i < blocks; ++i) {
      uint32_t v;
      std::memcpy(&v, in + 4 * i, 4);
      uint16_t texel[4];
      texel[0] = FieldTo16(v & ((1u << x_bits) - 1), x_bits, is_signed);
      texel[1] = FieldTo16((v >> x_bits) & 0x7FF, 11, is_signed);
      texel[2] = texel[3] = FieldTo16(v >> (32 - z_bits), z_bits, is_signed);
      std::memcpy(out + 8 * i, texel, 8);
    }
  } else if (base == kTex_Cr_Y1_Cb_Y0_REP || base == kTex_Y1_Cr_Y0_Cb_REP) {
    // Octets du bloc : Y0 Cb Y1 Cr (G8B8G8R8_422 de l'hote du runtime) ou Cb Y0 Cr Y1 (B8G8R8G8_422).
    const bool gbgr = base == kTex_Cr_Y1_Cb_Y0_REP;
    for (size_t i = 0; i < blocks; ++i) {
      const uint8_t* p = in + 4 * i;
      const uint8_t cr = p[gbgr ? 3 : 2], cb = p[gbgr ? 1 : 0];
      for (uint32_t k = 0; k < 2; ++k) {
        uint8_t* texel = out + 8 * i + 4 * k;
        texel[0] = cr;
        texel[1] = p[(gbgr ? 0 : 1) + 2 * k];
        texel[2] = texel[3] = cb;
      }
    }
  } else if (base == kTex_CTX1) {
    const size_t row_texels = size_t(blocks_x) * 4;
    for (size_t k = 0; k < blocks; ++k) {
      const uint8_t* b = in + 8 * k;
      uint8_t palette[4][2] = {{b[1], b[0]}, {b[3], b[2]}};
      for (uint32_t c = 0; c < 2; ++c) {
        palette[2][c] = uint8_t((2 * palette[0][c] + palette[1][c]) / 3);
        palette[3][c] = uint8_t((palette[0][c] + 2 * palette[1][c]) / 3);
      }
      for (uint32_t i = 0; i < 16; ++i)
        std::memcpy(out + ((k / blocks_x * 4 + i / 4) * row_texels + k % blocks_x * 4 + i % 4) * 2,
                    palette[(b[4 + i / 4] >> (2 * (i % 4))) & 3], 2);
    }
  } else if (base == kTex_24_8 || base == kTex_24_8_FLOAT) {
    for (size_t i = 0; i < blocks; ++i) {
      uint32_t v;
      std::memcpy(&v, in + 4 * i, 4);
      const uint32_t depth = v >> 8;
      // UNORM24 comme le runtime (UNorm24To32) : n + (n >> 23), sur 2^24.
      const float value = base == kTex_24_8 ? float(depth + (depth >> 23)) * (1.0f / float(1 << 24)) : Depth20e4(depth);
      std::memcpy(out + 4 * i, &value, 4);
    }
  } else if (base == kTex_32_32_32_FLOAT) {
    for (size_t i = 0; i < blocks; ++i) {
      std::memcpy(out + 16 * i, in + 12 * i, 12);
      std::memcpy(out + 16 * i + 12, in + 12 * i + 8, 4);
    }
  } else if (base == kTex_6_5_5) {
    for (size_t i = 0; i < blocks; ++i) {
      const uint32_t v = uint32_t(in[2 * i]) | uint32_t(in[2 * i + 1]) << 8;
      const uint32_t x = v & 31, y = (v >> 5) & 31, z = v >> 10;
      out[4 * i + 0] = uint8_t(x << 3 | x >> 2);
      out[4 * i + 1] = uint8_t(y << 3 | y >> 2);
      out[4 * i + 2] = out[4 * i + 3] = uint8_t(z << 2 | z >> 4);
    }
  } else {
    const bool rgb565 = base == kTex_5_6_5;
    for (size_t i = 0; i < blocks; ++i) {
      const uint32_t v = uint32_t(in[2 * i]) | uint32_t(in[2 * i + 1]) << 8;
      if (rgb565) {
        const uint32_t x = v & 31, y = (v >> 5) & 63, z = v >> 11;
        out[4 * i + 0] = uint8_t(x << 3 | x >> 2);
        out[4 * i + 1] = uint8_t(y << 2 | y >> 4);
        out[4 * i + 2] = out[4 * i + 3] = uint8_t(z << 3 | z >> 2);
      } else {
        for (uint32_t c = 0; c < 4; ++c) out[4 * i + c] = uint8_t(((v >> (4 * c)) & 0xF) * 17);
      }
    }
  }
}

// k_1_5_5_5 : mots de 16 bits en ordre hote (octets deja echanges a l'untile) -> RGBA8 (bits etendus par replication des bits hauts).
inline void Expand1555(const uint8_t* in, size_t texels, uint8_t* out) {
  for (size_t i = 0; i < texels; ++i) {
    const uint32_t v = uint32_t(in[2 * i]) | uint32_t(in[2 * i + 1]) << 8;
    const uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
    out[4 * i + 0] = uint8_t(r << 3 | r >> 2);
    out[4 * i + 1] = uint8_t(g << 3 | g >> 2);
    out[4 * i + 2] = uint8_t(b << 3 | b >> 2);
    out[4 * i + 3] = (v & 0x8000) ? 255 : 0;
  }
}

// k_1_5_5_5 lu en entiers : A1 R5 G5 B5 -> (R, G, B, A) demi-flottants = valeurs brutes des champs (0..31, A 0 ou 1) fois `scale` (puissance de 2).
// Les entiers 0..31 sont exacts en demi-flottant : table des 32 valeurs, un texel = 4 mots de 16 bits.
inline uint16_t SmallIntToHalf(uint32_t v, int exp_adjust) {
  if (!v) return 0;
  uint32_t e = 0;
  while ((v >> (e + 1)) != 0) ++e;   // e = log2(v)
  const uint32_t mantissa = (v << (10 - e)) & 0x3FF;
  return uint16_t(((e + 15 + exp_adjust) << 10) | mantissa);
}
inline void Expand1555Integer(const uint8_t* in, size_t texels, float scale, uint16_t* out) {
  int exp_adjust = 0;
  while (scale >= 2.0f) { scale *= 0.5f; ++exp_adjust; }
  while (scale < 1.0f && scale > 0.0f) { scale *= 2.0f; --exp_adjust; }
  uint16_t table[32];
  for (uint32_t v = 0; v < 32; ++v) table[v] = SmallIntToHalf(v, exp_adjust);
  for (size_t i = 0; i < texels; ++i) {
    const uint32_t v = uint32_t(in[2 * i]) | uint32_t(in[2 * i + 1]) << 8;
    out[4 * i + 0] = table[(v >> 10) & 31];
    out[4 * i + 1] = table[(v >> 5) & 31];
    out[4 * i + 2] = table[v & 31];
    out[4 * i + 3] = table[v >> 15];
  }
}

// DXT5A : blocs de 8 octets (deux references a0 a1, 16 indices de 3 bits) -> un octet par texel (la composante rouge ; l'echange est dans
// la constante de fetch). Les blocs sont deja en ordre hote (octets echanges a l'untile, comme DXT3A ci-dessus).
inline void ExpandDXT5A(const uint8_t* blocks, uint32_t blocks_x, uint32_t blocks_y, uint8_t* out) {
  const size_t row_texels = size_t(blocks_x) * 4;
  for (uint32_t by = 0; by < blocks_y; ++by) {
    for (uint32_t bx = 0; bx < blocks_x; ++bx) {
      const uint8_t* b = blocks + (size_t(by) * blocks_x + bx) * 8;
      const uint32_t a0 = b[0], a1 = b[1];
      uint8_t palette[8] = {uint8_t(a0), uint8_t(a1)};
      if (a0 > a1) {
        for (uint32_t k = 1; k <= 6; ++k) palette[1 + k] = uint8_t(((7 - k) * a0 + k * a1) / 7);
      } else {
        for (uint32_t k = 1; k <= 4; ++k) palette[1 + k] = uint8_t(((5 - k) * a0 + k * a1) / 5);
        palette[6] = 0;
        palette[7] = 255;
      }
      uint64_t bits = 0;
      for (int i = 7; i >= 2; --i) bits = bits << 8 | b[i];
      for (uint32_t i = 0; i < 16; ++i)
        out[(size_t(by) * 4 + i / 4) * row_texels + size_t(bx) * 4 + i % 4] = palette[(bits >> (3 * i)) & 7];
    }
  }
}

// Offset of block (x, y, z) in a tiled 3D volume (pitch and height in
// blocks), from the runtime's texture util (XGRAPHICS::TileVolume).
inline int32_t TiledOffset3D(int32_t x, int32_t y, int32_t z, uint32_t pitch, uint32_t height,
                             uint32_t bytes_per_block_log2) {
  pitch = (pitch + 31) & ~31u;
  height = (height + 31) & ~31u;
  const int32_t macro_outer = ((y >> 4) + (z >> 2) * int32_t(height >> 4)) * int32_t(pitch >> 5);
  const int32_t macro = ((((x >> 5) + macro_outer) << (bytes_per_block_log2 + 6)) & 0xFFFFFFF) << 1;
  const int32_t micro = (((x & 7) + ((y & 6) << 2)) << (bytes_per_block_log2 + 6)) >> 6;
  const int32_t offset_outer = ((y >> 3) + (z >> 2)) & 1;
  const int32_t offset1 = offset_outer + ((((x >> 3) + (offset_outer << 1)) & 3) << 1);
  const int32_t offset2 = ((macro + (micro & ~15)) << 1) + (micro & 15) +
                          ((z & 3) << (bytes_per_block_log2 + 6)) + ((y & 1) << 4);
  int32_t address = (offset1 & 1) << 3;
  address += (offset2 >> 6) & 7;
  address <<= 3;
  address += offset1 & ~1;
  address <<= 2;
  address += offset2 & ~511;
  address <<= 3;
  address += offset2 & 63;
  return address;
}

// Copies the base level of a tiled 3D texture into a linear host layout
// (rows of blocks, then slices), in host byte order. Returns the row pitch in
// bytes, or 0 if unsupported.
inline uint32_t UntileTexture3D(const uint8_t* physical, const TextureFetch& t, uint8_t* out) {
  const TextureBlock block = GetTextureBlock(t.format);
  if (!block.bytes || (block.bytes == 12 && t.tiled)) return 0;
  uint32_t log2 = 0;
  while ((1u << log2) < block.bytes) ++log2;
  const uint32_t pitch = (std::max(t.pitch, t.width) + block.size - 1) / block.size;
  const uint32_t blocks_x = (t.width + block.size - 1) / block.size;
  const uint32_t blocks_y = (t.height + block.height() - 1) / block.height();
  const uint32_t row_bytes = blocks_x * block.bytes;
  const uint8_t* src = physical + (t.address & 0x1FFFFFFF);
  // Lineaire (LUT 16x16x16 de Trials Fusion) : rangees alignees sur 256 octets, tranches sur 32 rangees.
  const size_t linear_row = (size_t(pitch) * block.bytes + 255) & ~size_t(255);
  const size_t linear_slice = linear_row * ((blocks_y + 31) & ~31u);
  for (uint32_t z = 0; z < t.depth; ++z) {
    for (uint32_t y = 0; y < blocks_y; ++y) {
      uint8_t* row = out + (size_t(z) * blocks_y + y) * row_bytes;
      if (!t.tiled) {
        std::memcpy(row, src + z * linear_slice + y * linear_row, row_bytes);
        continue;
      }
      for (uint32_t x = 0; x < blocks_x; ++x) {
        std::memcpy(row + x * block.bytes,
                    src + TiledOffset3D(int32_t(x), int32_t(y), int32_t(z), pitch, blocks_y, log2),
                    block.bytes);
      }
    }
  }
  SwapEndian(out, size_t(row_bytes) * blocks_y * t.depth, t.endian);
  return row_bytes;
}

// Copies the base level of slice `slice` of a texture out of guest memory
// into a linear host layout (rows of blocks), in host byte order. Returns the
// row pitch in bytes, or 0 if the format is not supported.
inline uint32_t UntileTexture(const uint8_t* physical, const TextureFetch& t, uint32_t slice,
                              uint8_t* out) {
  const TextureBlock block = GetTextureBlock(t.format);
  if (!block.bytes || (block.bytes == 12 && t.tiled)) return 0;
  uint32_t log2 = 0;
  while ((1u << log2) < block.bytes) ++log2;
  const uint32_t blocks_x = (t.width + block.size - 1) / block.size;
  const uint32_t blocks_y = (t.height + block.height() - 1) / block.height();
  const uint32_t pitch_blocks = std::max(t.pitch, t.width) / block.size;
  const uint32_t row_bytes = blocks_x * block.bytes;
  // Slices of the base level are padded to 32x32-block tiles and 4 KB.
  const uint32_t slice_bytes =
      (((pitch_blocks + 31) & ~31u) * ((blocks_y + 31) & ~31u) * block.bytes + 4095) & ~4095u;
  const uint8_t* src = physical + (t.address & 0x1FFFFFFF) + size_t(slice) * slice_bytes;
  const bool swap_rows = row_bytes % 4 == 0;  // voir UntileLevel
  ngpu_core::ParallelRows(blocks_y, 32768u / std::max(row_bytes, 1u) + 1, [&](uint32_t y0, uint32_t y1) {
  for (uint32_t y = y0; y < y1; ++y) {
    uint8_t* row = out + size_t(y) * row_bytes;
    if (t.tiled) {
      // Le pavage garde contigues des plages alignees de TiledRun blocs (16 octets, 8 blocs d'un octet) : un calcul d'adresse et
      // une copie par plage au lieu d'un par bloc.
      const uint32_t run = TiledRun(log2);
      uint32_t x = 0;
      for (; x + run <= blocks_x; x += run)
        std::memcpy(row + x * block.bytes, src + TiledOffset2D(int32_t(x), int32_t(y), pitch_blocks, log2), size_t(run) << log2);
      for (; x < blocks_x; ++x)
        std::memcpy(row + x * block.bytes, src + TiledOffset2D(int32_t(x), int32_t(y), pitch_blocks, log2), block.bytes);
    } else {
      // Linear rows are 256-byte aligned.
      std::memcpy(row, src + size_t(y) * ((pitch_blocks * block.bytes + 255) & ~255u), row_bytes);
    }
  }
  if (swap_rows) SwapEndian(out + size_t(y0) * row_bytes, size_t(row_bytes) * (y1 - y0), t.endian);
  });
  if (!swap_rows) SwapEndian(out, size_t(row_bytes) * blocks_y, t.endian);
  return row_bytes;
}

}  // namespace xenos
