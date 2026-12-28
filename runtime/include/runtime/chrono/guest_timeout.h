/**
 * @file        runtime/chrono/guest_timeout.h
 * @brief       Délais du noyau invité (LARGE_INTEGER, unités de 100 ns) : négatif = relatif, positif = date absolue
 *              (depuis le 1er janvier 1601, horloge de KeQuerySystemTime), 0 = ne pas attendre.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>

namespace runtime::chrono {

// Unités de 100 ns restant à attendre à la date invitée `now`. INT64_MIN (Sleep(INFINITE) de la XDK) est admis.
constexpr uint64_t GuestTimeoutTicks(int64_t timeout, uint64_t now) {
  if (timeout < 0) return uint64_t(0) - static_cast<uint64_t>(timeout);
  const uint64_t due = static_cast<uint64_t>(timeout);
  return due > now ? due - now : 0;
}

// Arrondi au-dessus : une attente ne finit jamais avant son échéance, et un délai de moins de 1 ms n'est pas un sondage.
constexpr uint32_t GuestTimeoutMillis(int64_t timeout, uint64_t now) {
  const uint64_t ms = (GuestTimeoutTicks(timeout, now) + 9999) / 10000;
  return static_cast<uint32_t>(std::min<uint64_t>(ms, std::numeric_limits<uint32_t>::max()));
}

// Borné à un siècle : au-delà, l'échéance déborderait des nanosecondes de l'horloge hôte.
constexpr std::chrono::microseconds GuestTimeoutMicros(int64_t timeout, uint64_t now) {
  constexpr uint64_t kCentury = std::chrono::microseconds(std::chrono::hours(24 * 365 * 100)).count();
  return std::chrono::microseconds(std::min((GuestTimeoutTicks(timeout, now) + 9) / 10, kCentury));
}

}  // namespace runtime::chrono
