// SPDX-License-Identifier: GPL-3.0-or-later
// Boucles CPU du rendu réparties sur quelques fils : dépavage et empreinte des textures, recopie des résultats du GPU en mémoire
// invitée (dashnui : ~7 ms par tampon sur un seul fil, pour 3 tampons par image de la Kinect). Les tranches sont disjointes : le
// résultat est le même octet pour octet qu'en un seul fil.
#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace ngpu_core {

class Workers {
 public:
  static Workers& Get() {
    static Workers* w = new Workers;  // jamais détruit : les fils servent jusqu'à la fin du processus
    return *w;
  }

  // fn(début, fin) sur [0, n), par tranches d'au moins `grain`. Fils occupés par un autre appelant, ou travail trop petit :
  // tout se fait sur le fil appelant, sans attendre.
  void Run(uint32_t n, uint32_t grain, const std::function<void(uint32_t, uint32_t)>& fn) {
    if (!n) return;
    grain = std::max(grain, 1u);
    if (threads_ == 0 || n < 2 * grain || !owner_.try_lock()) {
      fn(0, n);
      return;
    }
    std::lock_guard<std::mutex> owned(owner_, std::adopt_lock);
    const uint32_t parts = std::min((threads_ + 1) * 2, n / grain);
    {
      std::lock_guard<std::mutex> l(mu_);
      fn_ = &fn;
      n_ = n;
      parts_ = parts;
      next_ = 0;
      pending_ = parts;
      ++generation_;
    }
    wake_.notify_all();
    Work();
    std::unique_lock<std::mutex> l(mu_);
    done_.wait(l, [this] { return pending_ == 0 && active_ == 0; });
    fn_ = nullptr;
  }

 private:
  Workers() {
    // DASH_NGPU_THREADS = fils en tout (appelant compris) ; 1 : aucun fil ajouté. Défaut : 4, moins sur une petite machine.
    const char* e = std::getenv("DASH_NGPU_THREADS");
    const uint32_t hw = std::max(1u, std::thread::hardware_concurrency());
    const uint32_t total = e ? std::max(1, std::atoi(e)) : std::min(4u, std::max(1u, hw / 2));
    threads_ = total - 1;
    for (uint32_t i = 0; i < threads_; ++i)
      std::thread([this] {
        uint64_t seen = 0;
        for (;;) {
          {
            std::unique_lock<std::mutex> l(mu_);
            wake_.wait(l, [&] { return generation_ != seen; });
            seen = generation_;
            if (!fn_) continue;
            ++active_;
          }
          Work();
          std::lock_guard<std::mutex> l(mu_);
          --active_;
          done_.notify_all();
        }
      }).detach();
  }

  void Work() {
    for (;;) {
      uint32_t i, n, parts;
      const std::function<void(uint32_t, uint32_t)>* fn;
      {
        std::lock_guard<std::mutex> l(mu_);
        if (!fn_ || next_ >= parts_) return;
        i = next_++;
        n = n_;
        parts = parts_;
        fn = fn_;
      }
      (*fn)(uint32_t(uint64_t(n) * i / parts), uint32_t(uint64_t(n) * (i + 1) / parts));
      std::lock_guard<std::mutex> l(mu_);
      if (--pending_ == 0) done_.notify_all();
    }
  }

  std::mutex owner_, mu_;
  std::condition_variable wake_, done_;
  const std::function<void(uint32_t, uint32_t)>* fn_ = nullptr;
  uint32_t threads_ = 0, n_ = 0, parts_ = 0, next_ = 0, pending_ = 0, active_ = 0;
  uint64_t generation_ = 0;
};

inline void ParallelRows(uint32_t n, uint32_t grain, const std::function<void(uint32_t, uint32_t)>& fn) {
  Workers::Get().Run(n, grain, fn);
}

}  // namespace ngpu_core
