// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - parcours des flux du GPU, sans dependance au runtime (tools/tests/test_gpu_stream.py) : paquets PM4 d'un tampon de
// commandes, blocs exec du flux de controle d'un microcode. Octets invites (grand boutisme).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "xenos_decode.h"

namespace ngpu {

// Paquets de `words` mots : write(registre, valeur) par mot des paquets de type 0 et 1, packet(opcode, arguments, nombre) par paquet de
// type 3. Un paquet de type 3 que la fin du tampon coupe n'est pas execute. Renvoie le nombre de paquets.
template <typename Write, typename Packet>
uint64_t WalkPm4(const uint8_t* p, uint32_t words, Write&& write, Packet&& packet) {
  const auto word = [&](uint32_t k) { return xenos::LoadBE32(p + 4 * size_t(k)); };
  uint64_t packets = 0;
  for (uint32_t i = 0; i < words;) {
    const uint32_t h = word(i), n = ((h >> 16) & 0x3FFF) + 1;
    ++packets;
    switch (h >> 30) {
      case 0: {   // registres consecutifs, ou n fois le meme (bit 15)
        const uint32_t reg = h & 0x7FFF;
        for (uint32_t k = 0; k < n && i + 1 + k < words; ++k) write(reg + ((h & 0x8000) ? 0 : k), word(i + 1 + k));
        i += 1 + n;
        break;
      }
      case 1:   // deux registres
        if (i + 2 < words) {
          write(h & 0x7FF, word(i + 1));
          write((h >> 11) & 0x7FF, word(i + 2));
        }
        i += 3;
        break;
      case 2:   // remplissage
        ++i;
        break;
      default:
        if (i + n < words) packet((h >> 8) & 0x7F, p + 4 * size_t(i + 1), n);
        i += 1 + n;
        break;
    }
  }
  return packets;
}

// Mots [read, write) d'un anneau de `size` mots. S'il se replie, ses deux morceaux sont mis bout a bout dans `line` : un paquet peut
// chevaucher la fin de l'anneau, sa suite lue a part passait pour des en-tetes de paquets.
inline const uint8_t* RingSpan(const uint8_t* ring, uint32_t size, uint32_t read, uint32_t write, std::vector<uint8_t>& line, uint32_t* words) {
  if (read <= write) {
    *words = write - read;
    return ring + 4 * size_t(read);
  }
  *words = size - read + write;
  line.resize(size_t(*words) * 4);
  std::memcpy(line.data(), ring + 4 * size_t(read), size_t(size - read) * 4);
  std::memcpy(line.data() + size_t(size - read) * 4, ring, size_t(write) * 4);
  return line.data();
}

// Blocs exec (exec, cexec, cexec_pred, cexec_pred_clean et leurs fins) du flux de controle d'un microcode de `dwords` mots :
// block(adresse, nombre d'instructions, sequence ; bit pair 2i = l'instruction i est un fetch). Deux instructions de controle de 48 bits
// par triplet de mots ; la section de controle s'arrete a la plus petite adresse d'execution. L'adresse d'une boucle, d'un saut ou d'un
// appel est un numero d'instruction de controle, pas une adresse d'execution. block renvoie faux pour s'arreter.
template <typename Block>
void ForEachExecBlock(const uint8_t* ucode, uint32_t dwords, Block&& block) {
  uint32_t limit = dwords / 3;
  for (uint32_t slot = 0; slot < 2 * limit; ++slot) {
    const uint8_t* d = ucode + 12 * size_t(slot / 2);
    const uint64_t lo = xenos::LoadBE32(d), mid = xenos::LoadBE32(d + 4), hi = xenos::LoadBE32(d + 8);
    const uint64_t cf = (slot & 1) ? ((mid >> 16) | (hi << 16)) : (lo | ((mid & 0xFFFF) << 32));
    const uint32_t op = (cf >> 44) & 0xF, address = cf & 0xFFF;
    if (!((op >= 1 && op <= 6) || op == 13 || op == 14)) continue;
    if (address) limit = std::min(limit, address);
    if (!block(address, uint32_t(cf >> 12) & 7, uint32_t(cf >> 16) & 0xFFF)) return;
  }
}

// Plus grande fin de bloc exec (adresse + nombre, en instructions de 3 mots) ; 0 si aucun bloc.
inline uint32_t MicrocodeEnd(const uint8_t* ucode, uint32_t dwords) {
  uint32_t end = 0;
  ForEachExecBlock(ucode, dwords, [&](uint32_t address, uint32_t count, uint32_t) {
    end = std::max(end, address + count);
    return true;
  });
  return end;
}

// Un microcode entier de `dwords` mots commence-t-il ici ? Tous les blocs exec restent dedans, l'un d'eux termine le programme et un NOP de
// controle est nul. Meme regle que `microcode_ok` (tools/scan_shaders.py) ; mesure : vraie pour les 3 497 microcodes captures de quatre jeux.
inline bool MicrocodeCoherent(const uint8_t* ucode, uint32_t dwords) {
  uint32_t limit = dwords / 3;
  const uint32_t total = limit;
  bool ended = false;
  for (uint32_t slot = 0; slot < 2 * limit; ++slot) {
    const uint8_t* d = ucode + 12 * size_t(slot / 2);
    const uint64_t lo = xenos::LoadBE32(d), mid = xenos::LoadBE32(d + 4), hi = xenos::LoadBE32(d + 8);
    const uint64_t cf = (slot & 1) ? ((mid >> 16) | (hi << 16)) : (lo | ((mid & 0xFFFF) << 32));
    const uint32_t op = (cf >> 44) & 0xF, address = cf & 0xFFF, count = uint32_t(cf >> 12) & 7;
    if (op == 0 && cf != 0 && !ended) return false;
    if (!((op >= 1 && op <= 6) || op == 13 || op == 14)) continue;
    if (address + count > total || (count && address <= slot / 2)) return false;
    if (count) limit = std::min(limit, address);
    ended = ended || op == 2 || op == 4 || op == 6 || op == 14;
  }
  return ended;
}

// Le microcode ecrit-il eA (export memoire) ? exportData, et eA (32) pour destination vectorielle ou scalaire.
inline bool MicrocodeExportsMemory(const uint8_t* ucode, uint32_t dwords) {
  bool exports = false;
  ForEachExecBlock(ucode, dwords, [&](uint32_t address, uint32_t count, uint32_t sequence) {
    for (uint32_t i = 0; i < count && (address + i + 1) * 3 <= dwords; ++i) {
      if ((sequence >> (2 * i)) & 1) continue;   // fetch
      const uint32_t w = xenos::LoadBE32(ucode + 12 * size_t(address + i));
      exports |= ((w >> 15) & 1) && ((w & 0x3F) == 32 || ((w >> 8) & 0x3F) == 32);
    }
    return !exports;
  });
  return exports;
}

}  // namespace ngpu
