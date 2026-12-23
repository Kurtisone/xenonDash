// Provenance de l'indice des vfetch d'un vertex shader : le sommet courant (r0.x tel que le materiel le pose), servi par les
// entrees de sommet, ou un indice calcule par le shader (palette d'os, instances d'Unreal Engine 3 : r0.y = indice / sommets du
// maillage, r0.z = reste), lu en memoire (xeIndexedVertexFetch). Partage par XenosRecomp et le rendu : meme decision des deux cotes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ngpu_core {

// Par adresse d'instruction du microcode du conteneur (gros-boutiste, non patche par D3D) : vrai si c'est un vfetch a indice calcule.
// Parcours lineaire des clauses : un ecrit de r0.x, meme predique, rend calcules les vfetch suivants. Un mini-fetch reprend l'indice
// du dernier vfetch complet.
inline std::vector<bool> ComputedVertexIndices(const uint8_t* microcode, size_t size) {
  const size_t count = size / 12;
  const auto word = [&](size_t instruction, uint32_t w) {
    const uint8_t* p = microcode + instruction * 12 + w * 4;
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
  };
  std::vector<bool> computed(count);
  size_t end = count;
  bool rewritten = false;  // r0.x n'est plus l'indice du sommet
  bool last = false, any = false;
  for (size_t pair = 0; pair < end; ++pair) {
    const uint32_t a = word(pair, 0), b = word(pair, 1), c = word(pair, 2);
    const uint32_t low[2] = {a, b >> 16 | c << 16}, high[2] = {b & 0xFFFF, c >> 16};
    for (uint32_t half = 0; half < 2; ++half) {
      const uint32_t opcode = high[half] >> 12;
      if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14)) continue;  // clauses exec seulement
      const uint32_t address = low[half] & 0xFFF, instructions = (low[half] >> 12) & 7, sequence = (low[half] >> 16) & 0xFFF;
      if (instructions && address < end) end = address;  // le code suit le flot de controle
      for (uint32_t i = 0; i < instructions && address + i < count; ++i) {
        const size_t at = address + i;
        const uint32_t w0 = word(at, 0), w1 = word(at, 1);
        if ((sequence >> (2 * i)) & 1) {
          if ((w0 & 0x1F) == 0) {
            const uint32_t source = (w0 >> 5) & 0x3F, component = w0 >> 30;
            const bool mini = (w1 >> 30) & 1;
            if (!mini || !any) last = source != 0 || component != 0 || rewritten;
            any |= !mini;
            computed[at] = last;
          }
          if (((w0 >> 12) & 0x3F) == 0 && (w1 & 7) != 7) rewritten = true;
        } else if (!((w0 >> 15) & 1)) {  // ALU sans export
          if (((w0 & 0x3F) == 0 && (w0 >> 16) & 1) || (((w0 >> 8) & 0x3F) == 0 && (w0 >> 20) & 1)) rewritten = true;
        }
      }
    }
  }
  return computed;
}

}  // namespace ngpu_core
