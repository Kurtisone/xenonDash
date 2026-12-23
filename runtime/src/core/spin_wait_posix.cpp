/**
 * @file        core/spin_wait_posix.cpp
 * @brief       Attente active du code invité (`db16cyc` dans une boucle qui relit un état)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <time.h>
#include <x86intrin.h>

#include <runtime/ppc/func.h>

namespace {

// Tops du TSC (2 à 4 GHz) : 1 << 18 = 65 à 130 µs. Les verrous courts et les barrières entre fils presque synchrones finissent
// avant ; au-delà, l'autre fil a pour des millisecondes de travail et un réveil retardé de quelques dizaines de µs ne coûte rien.
constexpr uint64_t kSpinTicks = 1 << 18;
// Plus long entre deux appels = une autre attente (ou un fil préempté, ou un TSC décalé d'un cœur à l'autre) : on repart de zéro.
constexpr uint64_t kGapTicks = 1 << 15;
constexpr long kSleepNs = 20'000;  // + la marge de réveil de Linux (50 µs par défaut)

bool SleepAllowed() {
  static const bool allowed = [] {
    const char* v = std::getenv("XD_SPIN_WAIT");
    return !v || std::strcmp(v, "0") != 0;
  }();
  return allowed;
}

}  // namespace

void rt_spin_wait() noexcept {
  thread_local uint64_t start = 0, last = 0;
  const uint64_t now = __rdtsc();
  if (now - last > kGapTicks)
    start = now;
  if (now - start < kSpinTicks || !SleepAllowed()) {
    last = now;
    _mm_pause();
    return;
  }
  const timespec pause{0, kSleepNs};
  nanosleep(&pause, nullptr);
  last = __rdtsc();
}
