// Horloge des cumuls statistiques pris a chaque dessin, texture ou tampon.
//
// steady_clock coute ~20 ns avec le TSC mais ~1,2 us quand le noyau l'a ecarte (HPET, courant sur les portables Ryzen) : a 16 000
// lectures par image, la moitie du temps du fil de rendu. L'horloge grossiere du noyau (4 ns) avance par tops de 1 a 4 ms : un
// intervalle isole ne vaut rien, mais la somme de milliers d'intervalles reste juste en moyenne. Pour une decision (budget, delai)
// ou une mesure unique : steady_clock.
#pragma once

#include <chrono>
#include <ctime>

struct StatClock {
  using duration = std::chrono::nanoseconds;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<StatClock>;
  static constexpr bool is_steady = true;

  static time_point now() noexcept {
#ifdef CLOCK_MONOTONIC_COARSE
    timespec t;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &t);
    return time_point(std::chrono::seconds(t.tv_sec) + std::chrono::nanoseconds(t.tv_nsec));
#else
    return time_point(std::chrono::duration_cast<duration>(std::chrono::steady_clock::now().time_since_epoch()));
#endif
  }
  static double MsSince(time_point start) noexcept { return std::chrono::duration<double, std::milli>(now() - start).count(); }
};
