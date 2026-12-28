// Formats de sommets Xenos sans équivalent hôte : réécrits sur place, mot par mot (32 bits déjà petit-boutistes), au chargement du flux.
// Même décodage que xeVertexDecode (xenosrecomp/XenosRecomp/shader_common.h).
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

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

// 10_11_11 (x, y sur 11 bits) et 11_11_10 (x sur 10 bits) -> 2_10_10_10, w = 1 : 10 bits par composante (le bit bas des 11 bits est perdu).
// Valeurs normalisées seulement : des entiers de 11 bits n'y tiennent pas.
inline uint32_t To2101010(uint32_t word, uint32_t format, bool is_signed) {
  const uint32_t x_bits = format == xenos::k_11_11_10 ? 10 : 11, y_bits = 11, z_bits = 32 - x_bits - y_bits;
  const auto top10 = [](uint32_t value, uint32_t width) { return (value >> (width - 10)) & 0x3FFu; };
  const uint32_t x = top10(word & ((1u << x_bits) - 1), x_bits);
  const uint32_t y = top10((word >> x_bits) & ((1u << y_bits) - 1), y_bits);
  const uint32_t z = top10(word >> (x_bits + y_bits), z_bits);
  return x | y << 10 | z << 20 | (is_signed ? 1u : 3u) << 30;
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

}  // namespace ngpu_core::vertex_convert
