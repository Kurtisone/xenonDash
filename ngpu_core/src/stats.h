// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - compteurs du moteur de rendu (Renderer::stats). Draw en touche une dizaine par dessin : une chaine litterale est
// trouvee par son adresse, sans fabriquer de std::string ni parcourir un arbre ; les textes composes restent dans une table par texte.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace native_gpu {

class Stats {
 public:
  // Chaine de duree de vie statique (litterale) seulement.
  uint32_t& operator[](const char* literal) {
    const size_t start = (reinterpret_cast<uintptr_t>(literal) * 0x9E3779B97F4A7C15ull) >> (64 - kBits);
    for (size_t probe = 0; probe < 16; ++probe) {
      Entry& entry = literals_[(start + probe) & (literals_.size() - 1)];
      if (entry.text == literal) return entry.count;
      if (!entry.text) {
        entry.text = literal;
        return entry.count;
      }
    }
    return texts_[literal];
  }
  uint32_t& operator[](char* text) { return texts_[text]; }  // tampon local : copie
  uint32_t& operator[](const std::string& text) { return texts_[text]; }

  // Tout, par texte (une meme chaine peut avoir plusieurs adresses).
  std::map<std::string, uint32_t> All() const {
    std::map<std::string, uint32_t> all = texts_;
    for (const Entry& entry : literals_)
      if (entry.text) all[entry.text] += entry.count;
    return all;
  }

 private:
  static constexpr uint32_t kBits = 10;
  struct Entry {
    const char* text = nullptr;
    uint32_t count = 0;
  };
  std::array<Entry, size_t(1) << kBits> literals_{};
  std::map<std::string, uint32_t> texts_;
};

}  // namespace native_gpu
