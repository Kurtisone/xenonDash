// XenonDash — facade generique : tampons d'une image enregistree, recycles entre le fil du jeu et le fil de rendu.
//
// Chaque dessin copie l'etat D3D entier (13 Ko) dans l'arene de l'image. Une arene neuve par image, c'est autant de pages demandees au
// noyau puis rendues : mesure Kinect Adventures! 23/12, 17 700 fautes de page par seconde et la moitie d'un coeur passee dans le noyau.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace xd_front {

// Allocateur dont resize(n) laisse les octets ajoutes tels quels : l'appelant les ecrit tous. resize(n, 0) met toujours a zero.
template <class T>
struct UninitializedAllocator : std::allocator<T> {
  template <class U>
  struct rebind {
    using other = UninitializedAllocator<U>;
  };
  UninitializedAllocator() = default;
  template <class U>
  UninitializedAllocator(const UninitializedAllocator<U>&) {}
  template <class U>
  void construct(U* at) {
    ::new (static_cast<void*>(at)) U;
  }
  template <class U, class... Args>
  void construct(U* at, Args&&... args) {
    ::new (static_cast<void*>(at)) U(std::forward<Args>(args)...);
  }
};
using Arena = std::vector<uint8_t, UninitializedAllocator<uint8_t>>;

// Reserve de tampons vides qui gardent leur capacite. `Call` : type des appels enregistres.
template <class Call>
class FrameBuffers {
 public:
  static constexpr size_t kSpares = 6;                     // images en vol : enregistree, en attente, rendue, et celles de la NUI
  static constexpr size_t kLargestArena = size_t(64) << 20;  // au-dela (chargement hors norme), la memoire est rendue au systeme

  // Tampons vides d'une capacite d'au moins `calls` appels et `bytes` octets.
  void Take(std::vector<Call>& calls, Arena& arena, size_t call_count, size_t bytes) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!spares_.empty()) {
        size_t best = 0;   // la plus grande : les petites images (NUI) ne la gardent que le temps d'une image
        for (size_t i = 1; i < spares_.size(); ++i) {
          if (spares_[i].second.capacity() > spares_[best].second.capacity()) best = i;
        }
        std::swap(spares_[best], spares_.back());
        calls = std::move(spares_.back().first);
        arena = std::move(spares_.back().second);
        spares_.pop_back();
      }
    }
    calls.reserve(call_count);
    arena.reserve(bytes);
  }

  // Tampons d'une image rendue : plus rien ne doit pointer dedans.
  void Give(std::vector<Call>&& calls, Arena&& arena) {
    std::vector<Call> old_calls = std::move(calls);
    Arena old_arena = std::move(arena);
    if (!old_arena.capacity() || old_arena.capacity() > kLargestArena) return;
    old_calls.clear();
    old_arena.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    if (spares_.size() < kSpares) spares_.emplace_back(std::move(old_calls), std::move(old_arena));
  }

  size_t spares() {
    std::lock_guard<std::mutex> lock(mutex_);
    return spares_.size();
  }

 private:
  std::mutex mutex_;
  std::vector<std::pair<std::vector<Call>, Arena>> spares_;
};

}  // namespace xd_front
