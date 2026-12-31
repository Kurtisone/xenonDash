// Formats de sommets Xenos sans équivalent hôte : réécrits sur place, mot par mot (32 bits déjà petit-boutistes), au chargement du flux.
// Même décodage que xeVertexDecode (ngpu_core/translator/XenosRecomp/shader_common.h).
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "xenos_decode.h"

namespace ngpu_core::vertex_convert {

// Composante de « width » bits, normalisée (-1..1 ou 0..1).
inline float Normalized(uint32_t bits, uint32_t width, bool is_signed) {
  const uint32_t mask = width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1;
  bits &= mask;
  if (!is_signed) return float(double(bits) / double(mask));
  const int32_t value = int32_t(bits << (32 - width)) >> (32 - width);
  return float(std::max(double(value) / double(mask >> 1), -1.0));
}

// Entier 32 bits -> bits d'un flottant (entrée float du shader) : valeur entière, ou normalisée, fois 2^exp_adjust.
inline uint32_t IntToFloat(uint32_t word, bool is_signed, bool is_integer, int32_t exp_adjust) {
  const float value = !is_integer ? Normalized(word, 32, is_signed) : is_signed ? float(int32_t(word)) : float(word);
  return std::bit_cast<uint32_t>(std::ldexp(value, exp_adjust));
}

// x, y sur 11 bits, z sur 10 bits, signés : ce que décodent les normales uint4 des shaders (SPEC_CONSTANT_R11G11B10_NORMAL).
inline uint32_t PackNormal(float x, float y, float z) {
  const auto field = [](float value, int32_t one, uint32_t mask) {
    return uint32_t(std::clamp(int32_t(std::lround(value * float(one))), -one, one - 1)) & mask;
  };
  return field(x, 1024, 0x7FF) | field(y, 1024, 0x7FF) << 11 | field(z, 512, 0x3FF) << 22;
}

// Normale (usages NORMAL, TANGENT, BINORMAL) d'un format quelconque -> 10_11_11. « second » : mot suivant (16_16_16_16).
// Demi-mots : première composante en poids fort, comme les échanges de demi-mots des entrées flottantes (D3D patche le swizzle en yxwz).
inline uint32_t ToNormal(uint32_t first, uint32_t second, uint32_t format, bool is_signed) {
  const auto n = [is_signed](uint32_t bits, uint32_t width) { return Normalized(bits, width, is_signed); };
  switch (format) {
    case xenos::k_2_10_10_10: return PackNormal(n(first, 10), n(first >> 10, 10), n(first >> 20, 10));
    case xenos::k_11_11_10: return PackNormal(n(first, 10), n(first >> 10, 11), n(first >> 21, 11));
    case xenos::k_16_16: return PackNormal(n(first >> 16, 16), n(first, 16), 0.0f);
    case xenos::k_16_16_16_16: return PackNormal(n(first >> 16, 16), n(first, 16), n(second >> 16, 16));
    default: return PackNormal(n(first, 8), n(first >> 8, 8), n(first >> 16, 8));  // 8_8_8_8
  }
}

// Éléments sans format hôte exact (exp_adjust, entiers de 10 et 11 bits, bit bas des 11 bits) : 4 flottants dans un flux dérivé, le flux
// d'origine restant intact. Mot « conversion » :
//   signé | entier << 1 | format << 2 | exposant << 8 (6 bits signés) | fraction signée sans zéro << 14 | sortie entière (uint4) << 15
//   | choix << 16 (3 bits par composante du registre : 0-3 source, 4 zéro, 5 un ; swizzle exécuté rapporté à celui du conteneur).
constexpr uint32_t kIdentityChoice = 0 | 1 << 3 | 2 << 6 | 3 << 9;

inline uint32_t PackConversion(const xenos::VertexFetchInstruction& fetch, bool as_uint, uint32_t choice) {
  return uint32_t(fetch.is_signed) | uint32_t(fetch.is_integer || as_uint) << 1 | fetch.format << 2 | (uint32_t(fetch.exp_adjust) & 0x3F) << 8 |
         uint32_t(fetch.no_zero) << 14 | uint32_t(as_uint) << 15 | choice << 16;
}

inline uint32_t FormatWords(uint32_t format) {
  switch (format) {
    case xenos::k_16_16_16_16: case xenos::k_16_16_16_16_FLOAT: case xenos::k_32_32: case xenos::k_32_32_FLOAT: return 2;
    case xenos::k_32_32_32_FLOAT: return 3;
    case xenos::k_32_32_32_32: case xenos::k_32_32_32_32_FLOAT: return 4;
    default: return 1;
  }
}

// Demi-flottant Xenos : pas d'infini ni de NaN, l'exposant 31 est ordinaire.
inline float XenosHalf(uint32_t bits) {
  const uint32_t e = (bits >> 10) & 31, m = bits & 1023;
  const float value = e ? std::ldexp(float(m | 1024), int(e) - 25) : std::ldexp(float(m), -24);
  return bits & 0x8000 ? -value : value;
}

inline void Widen(const uint32_t (&w)[4], uint32_t conversion, uint32_t (&out)[4]) {
  using namespace xenos;
  const bool is_signed = conversion & 1, is_integer = conversion & 2, no_zero = conversion >> 14 & 1, as_uint = conversion >> 15 & 1;
  const uint32_t format = (conversion >> 2) & 0x3F;
  float v[4] = {0, 0, 0, 1};
  const auto n = [&](uint32_t bits, uint32_t width) {
    if (width < 32) bits &= (1u << width) - 1;
    const int32_t value = int32_t(bits << (32 - width)) >> (32 - width);
    if (is_integer) return is_signed ? float(value) : float(bits);
    if (is_signed && no_zero) return float((double(value) + 0.5) * 2.0 / (std::ldexp(1.0, int(width)) - 1.0));
    return Normalized(bits, width, is_signed);
  };
  switch (format) {
    case k_8_8_8_8: for (int i = 0; i < 4; ++i) v[i] = n(w[0] >> (8 * i), 8); break;
    case k_2_10_10_10: v[0] = n(w[0], 10); v[1] = n(w[0] >> 10, 10); v[2] = n(w[0] >> 20, 10); v[3] = n(w[0] >> 30, 2); break;
    case k_10_11_11: v[0] = n(w[0], 11); v[1] = n(w[0] >> 11, 11); v[2] = n(w[0] >> 22, 10); break;
    case k_11_11_10: v[0] = n(w[0], 10); v[1] = n(w[0] >> 10, 11); v[2] = n(w[0] >> 21, 11); break;
    case k_16_16_16_16: v[2] = n(w[1], 16); v[3] = n(w[1] >> 16, 16); [[fallthrough]];
    case k_16_16: v[0] = n(w[0], 16); v[1] = n(w[0] >> 16, 16); break;
    case k_16_16_16_16_FLOAT: v[2] = XenosHalf(w[1]); v[3] = XenosHalf(w[1] >> 16); [[fallthrough]];
    case k_16_16_FLOAT: v[0] = XenosHalf(w[0]); v[1] = XenosHalf(w[0] >> 16); break;
    case k_32: case k_32_32: case k_32_32_32_32: for (uint32_t i = 0; i < FormatWords(format); ++i) v[i] = n(w[i], 32); break;
    default: for (uint32_t i = 0; i < FormatWords(format); ++i) v[i] = std::bit_cast<float>(w[i]); break;
  }
  const int32_t exp_adjust = int32_t(conversion << 18) >> 26;
  // Exposant : tous les formats, flottants compris ; les composantes absentes du format gardent 0 et 1.
  const uint32_t present = format == k_10_11_11 || format == k_11_11_10 || format == k_32_32_32_FLOAT        ? 3
                           : format == k_16_16 || format == k_16_16_FLOAT || format == k_32_32 || format == k_32_32_FLOAT ? 2
                           : format == k_32 || format == k_32_FLOAT                                          ? 1
                                                                                                             : 4;
  for (uint32_t i = 0; i < present; ++i) v[i] = std::ldexp(v[i], exp_adjust);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t source = (conversion >> (16 + 3 * i)) & 7;
    const float value = source < 4 ? v[source] : source == 5 ? 1.0f : 0.0f;
    out[i] = !as_uint ? std::bit_cast<uint32_t>(value) : std::abs(value) < 4294967296.0f ? uint32_t(int64_t(value)) : 0;
  }
}

// Sommets du flux dérivé : 16 octets par élément. « guest » : flux déjà petit-boutiste ; pas nul : un seul sommet. Mots hors du flux : zéro.
inline uint32_t WideVertices(uint32_t size, uint32_t stride) { return stride ? (size + stride - 1) / stride : 1; }
inline void WidenStream(const uint8_t* guest, uint32_t size, uint32_t stride, const std::vector<std::pair<uint32_t, uint32_t>>& elements,
                        uint8_t* host) {
  for (uint32_t vertex = 0, count = WideVertices(size, stride); vertex < count; ++vertex) {
    for (const auto& [offset, conversion] : elements) {
      const uint64_t at = uint64_t(vertex) * stride + offset;
      const uint32_t bytes = FormatWords((conversion >> 2) & 0x3F) * 4;
      uint32_t words[4] = {}, wide[4];
      if (at + bytes <= size) std::memcpy(words, guest + at, bytes);
      Widen(words, conversion, wide);
      std::memcpy(host, wide, 16);
      host += 16;
    }
  }
}

}  // namespace ngpu_core::vertex_convert
