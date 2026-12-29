// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - suites de registres Xenos rangees dans l'etat canonique (xenos_decode.h). Paquets et etat sont gros-boutistes : une suite
// contigue se copie telle quelle. Mesure Crackdown 29/12 : l'ecriture registre par registre prenait 60 % du rejeu des tampons de commandes.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "xenos_decode.h"

namespace xenos {

inline constexpr uint32_t kStateBlockSize = 256;  // grain du masque rendu par StoreRegisters

// Constantes adressees comme des registres : celles que l'etat range hors des groupes de D3D.
constexpr RegisterGroup kConstantGroups[] = {
    {0x4000, device::kVertexConstants, 0x400},    {0x4400, device::kPixelConstants, 0x400},     {0x4800, device::kFetchConstants, 0xC0},
    {0x4900, device::kVertexBoolConstants, 8},    {0x4908, device::kVertexLoopConstants, 0x20},  // VS puis PS
};

// Range `count` mots gros-boutistes dans les registres reg, reg + 1... ; ceux que l'etat ne tient pas sont ignores.
// Rend les blocs de kStateBlockSize octets ecrits (bit i = bloc i).
inline uint64_t StoreRegisters(uint8_t* state, uint32_t reg, const uint8_t* words, uint32_t count) {
  uint64_t blocks = 0;
  const uint32_t end = reg + count;
  const auto store = [&](const RegisterGroup& group) {
    const uint32_t from = std::max(reg, group.first), to = std::min(end, group.first + group.count);
    if (from >= to) return;
    const uint32_t at = group.offset + 4 * (from - group.first), size = 4 * (to - from);
    std::memcpy(state + at, words + 4 * size_t(from - reg), size);
    const uint32_t first = at / kStateBlockSize, last = (at + size - 1) / kStateBlockSize;
    blocks |= (~uint64_t(0) >> (63 - (last - first))) << first;
  };
  if (end > 0x4000)
    for (const RegisterGroup& group : kConstantGroups) store(group);
  if (reg < 0x4000)
    for (const RegisterGroup& group : kRegisterGroups) store(group);
  return blocks;
}

}  // namespace xenos
