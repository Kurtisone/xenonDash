#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace native_gpu {

// Table a adressage ouvert videe a chaque image sans rien liberer ni allouer. std::unordered_map allouait un noeud par fetch
// constante envoyee et les rendait tous a l'image suivante (Trials Evolution : premier appelant d'operator new du fil de rendu).
class FrameMap {
 public:
  // Valeur de `key` (0 si elle est nouvelle) et vrai si elle vient d'etre ajoutee. Le pointeur vaut jusqu'au prochain appel.
  std::pair<uint64_t*, bool> Insert(uint64_t key) {
    if (2 * (count_ + 1) > slots_.size()) Grow();
    const size_t mask = slots_.size() - 1;
    for (size_t i = Home(key) & mask;; i = (i + 1) & mask) {
      Slot& slot = slots_[i];
      if (slot.generation != generation_) {
        slot = {key, 0, generation_};
        ++count_;
        return {&slot.value, true};
      }
      if (slot.key == key) return {&slot.value, false};
    }
  }
  void Clear() {
    ++generation_;
    count_ = 0;
  }

 private:
  struct Slot {
    uint64_t key = 0, value = 0, generation = 0;
  };
  static size_t Home(uint64_t key) { return size_t((key * 0x9E3779B97F4A7C15ull) >> 32); }
  void Grow() {
    std::vector<Slot> old = std::move(slots_);
    slots_.assign(old.empty() ? 1024 : old.size() * 2, Slot{});
    const size_t mask = slots_.size() - 1;
    for (const Slot& slot : old) {
      if (slot.generation != generation_) continue;
      size_t i = Home(slot.key) & mask;
      while (slots_[i].generation == generation_) i = (i + 1) & mask;
      slots_[i] = slot;
    }
  }
  std::vector<Slot> slots_;
  size_t count_ = 0;
  uint64_t generation_ = 1;
};

}  // namespace native_gpu
