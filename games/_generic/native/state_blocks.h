// Etat du peripherique enregistre par blocs. D'un appel au suivant presque rien ne change : chaque appel porte une table de decalages
// (dans l'arene de l'image) et seuls les blocs modifies y sont recopies. Le rendu reconstitue un etat contigu ; la table est complete,
// donc un appel abandonne ou rendu dans un autre ordre reste juste.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "frame_arena.h"

namespace xd_front {

inline constexpr uint32_t kStateBlock = 256;

// Plage [at, end) de l'etat lue dans `source` (octet 0 = `at`) au lieu du peripherique.
struct StatePatch {
  uint32_t at = 0, end = 0;
  const uint8_t* source = nullptr;
};

// Cote enregistrement : un par flux d'appels (peripherique).
template <uint32_t Size>
class StateRecorder {
 public:
  static constexpr uint32_t kBlocks = Size / kStateBlock;
  static_assert(Size % kStateBlock == 0 && kBlocks <= 64);

  // Octets [at, at + size) de l'etat courant.
  void Write(uint32_t at, const uint8_t* source, uint32_t size) {
    while (size) {
      const uint32_t n = std::min(size, kStateBlock - at % kStateBlock);
      if (std::memcmp(last_ + at, source, n)) {
        std::memcpy(last_ + at, source, n);
        dirty_ |= uint64_t(1) << (at / kStateBlock);
      }
      at += n, source += n, size -= n;
    }
  }

  // Comme Write, les plages de `patches` (triees, disjointes) venant d'ailleurs.
  template <size_t N>
  void Write(uint32_t at, const uint8_t* source, uint32_t size, const StatePatch (&patches)[N]) {
    const uint32_t end = at + size;
    for (const StatePatch& p : patches) {
      if (p.end <= p.at || p.end <= at || p.at >= end) continue;
      if (p.at > at) {
        Write(at, source, p.at - at);
        source += p.at - at;
        at = p.at;
      }
      const uint32_t to = std::min(end, p.end);
      Write(at, p.source + (at - p.at), to - at);
      source += to - at;
      at = to;
    }
    if (at < end) Write(at, source, end - at);
  }

  // Recopie dans `arena` les blocs changes et rend le decalage de la table. `serial` identifie l'enregistrement auquel appartient
  // l'arene : un autre numero (image emportee) recopie tout.
  size_t Commit(Arena& arena, uint64_t serial) {
    if (serial != serial_) {
      serial_ = serial;
      dirty_ = kBlocks == 64 ? ~uint64_t(0) : (uint64_t(1) << kBlocks) - 1;
    }
    if (!dirty_) return table_at_;
    for (uint32_t i = 0; i < kBlocks; ++i) {
      if (!(dirty_ >> i & 1)) continue;
      table_[i] = uint32_t(arena.size());
      arena.insert(arena.end(), last_ + i * kStateBlock, last_ + (i + 1) * kStateBlock);
    }
    dirty_ = 0;
    table_at_ = arena.size();
    const uint8_t* table = reinterpret_cast<const uint8_t*>(table_);
    arena.insert(arena.end(), table, table + sizeof table_);
    return table_at_;
  }

  // Dernier etat enregistre, contigu : ce que la table rendue par le dernier Commit decrit.
  const uint8_t* last() const { return last_; }
  size_t last_table() const { return table_at_; }

 private:
  alignas(16) uint8_t last_[Size] = {};
  uint32_t table_[kBlocks] = {};
  size_t table_at_ = 0;
  uint64_t dirty_ = 0;
  uint64_t serial_ = 0;  // aucun enregistrement : les numeros commencent a 1
};

// Cote rendu : un par arene (les decalages n'ont de sens que dans la leur).
template <uint32_t Size>
class StateAssembler {
 public:
  static constexpr uint32_t kBlocks = Size / kStateBlock;

  StateAssembler() { std::fill(have_, have_ + kBlocks, UINT32_MAX); }

  // Etat contigu decrit par la table placee a `table` dans `arena` ; valable jusqu'au Load suivant.
  const uint8_t* Load(const Arena& arena, size_t table) {
    if (table == loaded_) return state_;
    uint32_t blocks[kBlocks];
    std::memcpy(blocks, arena.data() + table, sizeof blocks);
    for (uint32_t i = 0; i < kBlocks; ++i) {
      if (blocks[i] == have_[i]) continue;
      std::memcpy(state_ + i * kStateBlock, arena.data() + blocks[i], kStateBlock);
      have_[i] = blocks[i];
    }
    loaded_ = table;
    return state_;
  }

 private:
  alignas(16) uint8_t state_[Size] = {};
  uint32_t have_[kBlocks];
  size_t loaded_ = SIZE_MAX;
};

}  // namespace xd_front
