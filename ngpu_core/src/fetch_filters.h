// Filtres imposes par les tfetch d'un shader : chaque instruction peut remplacer ceux de la fetch constant (mag, min, mip a 3 et aniso a 7 :
// garder la constante). Un echantillonneur hote par emplacement de texture : deux tfetch du meme emplacement qui se contredisent gardent la
// constante pour ce champ (le filtre point 2D reste rendu par le shader traduit, tfetch2DPoint).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace ngpu_core {

// mag | min << 2 | mip << 4 | aniso << 6, champs de l'instruction.
constexpr uint16_t kKeepFilters = 0x1FF;

struct FetchFilters {
  std::array<uint16_t, 32> slot;
  bool conflict = false;  // deux tfetch d'un meme emplacement ne demandent pas la meme chose
  FetchFilters() { slot.fill(kKeepFilters); }
};

// `microcode` : gros-boutiste, celui du conteneur.
inline FetchFilters ReadFetchFilters(const uint8_t* microcode, size_t size) {
  const size_t count = size / 12;
  const auto word = [&](size_t instruction, uint32_t w) {
    const uint8_t* p = microcode + instruction * 12 + w * 4;
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
  };
  FetchFilters filters;
  uint32_t seen = 0;
  size_t end = count;
  for (size_t pair = 0; pair < end; ++pair) {
    const uint32_t a = word(pair, 0), b = word(pair, 1), c = word(pair, 2);
    const uint32_t low[2] = {a, b >> 16 | c << 16}, high[2] = {b & 0xFFFF, c >> 16};
    for (uint32_t half = 0; half < 2; ++half) {
      const uint32_t opcode = high[half] >> 12;
      if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14)) continue;  // clauses exec seulement
      const uint32_t address = low[half] & 0xFFF, instructions = (low[half] >> 12) & 7, sequence = (low[half] >> 16) & 0xFFF;
      if (instructions && address < end) end = address;  // le code suit le flot de controle
      for (uint32_t i = 0; i < instructions && address + i < count; ++i) {
        const uint32_t w0 = word(address + i, 0);
        if (!((sequence >> (2 * i)) & 1) || (w0 & 0x1F) != 1) continue;  // tfetch
        const uint32_t at = (w0 >> 20) & 0x1F;
        const uint16_t asked = uint16_t((word(address + i, 1) >> 12) & kKeepFilters);
        if (!(seen >> at & 1)) {
          filters.slot[at] = asked;
        } else if (filters.slot[at] != asked) {
          filters.conflict = true;
          for (const uint16_t field : {0x003, 0x00C, 0x030, 0x1C0})
            if ((filters.slot[at] ^ asked) & field) filters.slot[at] |= field;
        }
        seen |= 1u << at;
      }
    }
  }
  return filters;
}

// Applique les filtres de l'instruction a ceux de la fetch constant (xenos::TextureFetch) ; vrai si l'un d'eux change.
template <typename Fetch>
bool ApplyFetchFilters(uint16_t asked, Fetch& fetch) {
  bool changed = false;
  const auto set = [&](uint32_t value, uint32_t keep, uint32_t& field) {
    if (value == keep || value == field) return;
    field = value;
    changed = true;
  };
  set(asked & 3, 3, fetch.mag_filter);
  set(asked >> 2 & 3, 3, fetch.min_filter);
  set(asked >> 4 & 3, 3, fetch.mip_filter);
  set(asked >> 6 & 7, 7, fetch.aniso_filter);
  return changed;
}

}  // namespace ngpu_core
