// Compteurs d'appels par export (palier P-A du plan) : RT_EXPORT_STATS=<dossier> écrit <dossier>/exports-<pid>.bin,
// un fichier mappé (il survit à un SIGKILL), lu par tools/exports.py. Variable absente : un test de pointeur par appel.
#pragma once

#include <atomic>
#include <cstdint>

namespace runtime::exportstats {

// kind : 'e' export du runtime, 's' stub (valeur de retour inventée ou résiduelle). nullptr = comptage désactivé.
std::atomic<uint64_t>* Slot(const char* symbol, char kind) noexcept;

}  // namespace runtime::exportstats

#define RT_EXPORT_COUNT(symbol, kind)                                                             \
  do {                                                                                            \
    static std::atomic<uint64_t>* const rt_count_ = runtime::exportstats::Slot(#symbol, kind);    \
    if (rt_count_) rt_count_->fetch_add(1, std::memory_order_relaxed);                            \
  } while (0)
