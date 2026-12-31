// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - parcours des flux du GPU, sans dependance au runtime (tools/tests/test_gpu_stream.py) : paquets PM4 d'un tampon de
// commandes, blocs exec du flux de controle d'un microcode, shader de sommets charge en ligne. Octets invites (grand boutisme).
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "xenos_decode.h"

namespace ngpu {

// Recopie tardive d'une copie du GPU en memoire invitee, texel de 16 bits par texel de 16 bits. La recopie a une image de retard : ce que le
// processeur a ecrit depuis que le GPU a lu la memoire est plus recent qu'elle et reste (Trials Fusion : table de pages recopiee en entier par
// le GPU a chaque image, entrees que le chargeur y ajoute entre-temps).
class LateStores {
 public:
  // `before` : octets que la memoire avait quand le GPU l'a lue. Vrai si la memoire change.
  bool Store(uint8_t* at, uint32_t address, uint16_t before, uint16_t value) {
    if (value == before) return false;   // le GPU a recopie le texel tel quel
    std::atomic_ref<uint16_t> texel(*reinterpret_cast<uint16_t*>(at));
    uint16_t now = texel.load(std::memory_order_relaxed);
    if (now == value || (now != before && !Own(own_, address, now) && !Own(previous_, address, now))) return false;
    if (!texel.compare_exchange_strong(now, value, std::memory_order_relaxed)) return false;
    own_[address] = value;
    return true;
  }
  // Entre deux images : une copie demandee pendant l'une est recopiee a la fin de la suivante, apres celles de l'image d'avant.
  void NextFrame() {
    previous_.swap(own_);
    own_.clear();
  }

 private:
  using Texels = std::unordered_map<uint32_t, uint16_t>;   // texels changes par nos recopies : adresse, octets ecrits
  static bool Own(const Texels& texels, uint32_t address, uint16_t now) {
    const auto it = texels.find(address);
    return it != texels.end() && it->second == now;
  }
  Texels own_, previous_;
};

// Une rangee de `cols` blocs (1 << `log2` octets) d'une surface pavee : fn(decalage dans la surface, premier bloc, nombre) par plage contigue en
// memoire (TiledRun). L'adresse pavee est calculee une fois par plage, pas par bloc (table de pages de Trials : 560 000 texels par image).
template <typename Fn>
void ForTiledRow(uint32_t cols, uint32_t y, uint32_t pitch, uint32_t log2, Fn&& fn) {
  const uint32_t run = xenos::TiledRun(log2);
  for (uint32_t x = 0; x < cols; x += run)
    fn(uint32_t(xenos::TiledOffset2D(int32_t(x), int32_t(y), pitch, log2)), x, std::min(run, cols - x));
}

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

// Version du shader de sommets que le D3D du jeu charge vraiment, lue dans son tampon de commandes. Il corrige le microcode (vfetch : format,
// pas, decalage ; sorties reliees aux entrees du pixel shader) au moment du dessin : sur place dans l'objet quand il le peut, sinon (sorties a
// relier, GPU suppose encore lire l'objet) dans une copie mise en ligne dans le flux (IM_LOAD_IMMEDIATE), l'objet gardant des vfetch de
// format 0 : dessin sans position, invisible (videos Bink de Crackdown).
struct VertexShaderLoad {
  enum class Kind { kNone, kObject, kInline } kind = Kind::kNone;
  const uint8_t* microcode = nullptr;   // kInline : dans le flux
};
// Dernier chargement, dans `words` mots de flux, du shader de sommets de `dwords` mots dont le microcode est en `address` (physique). Recherche
// par signature de trois mots (en-tete avec sa longueur, type ou adresse, taille) et non de paquet en paquet : le bourrage entre deux segments
// n'est pas initialise. Les autres shaders (taille ou adresse differentes, variante de la passe de profondeur) sont ignores. La taille ne
// designe pas un shader en ligne : `object` (microcode de l'objet) doit avoir le meme premier mot de flux de controle, que la correction du
// D3D ne touche pas. Sans cela un shader interne du D3D de meme taille (effacement, resolution) etait pris pour le shader lie : tuiles
// d'eclairage de Trials HD sautees (« vertex element is not a vfetch »).
inline VertexShaderLoad LastVertexShaderLoad(const uint8_t* stream, size_t words, uint32_t address, uint32_t dwords,
                                             const uint8_t* object = nullptr) {
  using Kind = VertexShaderLoad::Kind;
  if (!dwords || dwords > 0x3FFE || words < 3) return {};
  const uint32_t immediate = 0xC0002B00u | (dwords + 1) << 16;
  for (size_t i = words - 2; i-- > 0;) {
    const uint8_t* p = stream + 4 * i;
    const uint32_t header = xenos::LoadBE32(p) & ~1u;   // bit 0 : paquet a predicat (tuiles)
    if (header != immediate && header != 0xC0012700u) continue;
    const uint32_t first = xenos::LoadBE32(p + 4), size = xenos::LoadBE32(p + 8);
    if (size != dwords) continue;
    if (header == immediate && !first && i + 3 + dwords <= words && (!object || !std::memcmp(object, p + 12, std::min(dwords, 3u) * 4)))
      return {Kind::kInline, p + 12};
    if (header == 0xC0012700u && first == address) return {Kind::kObject, nullptr};
  }
  return {};
}

}  // namespace ngpu
