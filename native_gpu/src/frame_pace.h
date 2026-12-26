// Limite d'images des jeux recompilés, appelée par les façades à chaque image (docs/ngpu_core.md).
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>

namespace ngpu {

// Le titre lie-t-il la bibliotheque Kinect (« NUI » dans les bibliotheques statiques de l'en-tete XEX) ?
inline bool TitleUsesKinect() {
  auto module = runtime::system::kernel_state()->GetExecutableModule();
  void* header = nullptr;
  if (!module || module->GetOptHeader(runtime::XEX_HEADER_STATIC_LIBRARIES, &header) != 0 || !header) return false;
  const auto* libs = static_cast<const runtime::xex2_opt_static_libraries*>(header);
  for (uint32_t i = 0; i < (libs->size - 4) / sizeof(runtime::xex2_opt_static_library); ++i)
    if (std::strncmp(libs->libraries[i].name, "NUI", 8) == 0) return true;
  return false;
}

// Cadence demandee par le titre, 0 : pas lue.
inline std::atomic<long> g_title_fps{0};

// Champ PresentationInterval du D3DDevice invite (decalage trouve par tools/d3d_match.py, 0 : introuvable) : 0 ou 1 = chaque
// retour de trame (60 images/s), 2 = un sur deux (30), 4 = un sur trois (20) ; autre (0x80000000, sans attente) : pas de cadence.
inline void NotePresentInterval(const uint8_t* base, uint32_t device, uint32_t offset) {
  if (!offset) return;
  uint32_t value = 0;
  std::memcpy(&value, base + device + offset, 4);
  value = __builtin_bswap32(value);
  g_title_fps.store(value <= 1 ? 60 : value == 2 ? 30 : value == 4 ? 20 : 0, std::memory_order_relaxed);
}

// DASH_NGPU_FPS=<n> impose une limite (pose par le Dashboard selon le reglage du joueur), 0 la retire ; sans elle la cadence
// demandee par le titre, sinon 60 (aucune pour un titre Kinect). Pas de dette d'images rapides apres un ralentissement.
// `while_waiting` (facultatif) occupe le fil pendant l'attente de la limite, jusqu'a l'echeance donnee.
inline void PaceSwap(void (*while_waiting)(void*, std::chrono::steady_clock::time_point) = nullptr, void* arg = nullptr) {
  static const long forced = [] {
    const char* e = std::getenv("DASH_NGPU_FPS");
    return e ? std::atol(e) : -1l;
  }();
  long fps = forced;
  if (fps < 0) {
    static const bool kinect = TitleUsesKinect();
    const long title = g_title_fps.load(std::memory_order_relaxed);
    fps = title ? title : kinect ? 0 : 60;
  }
  static std::atomic<long> logged{-1};
  static std::atomic<int> logs{0};
  if (logged.exchange(fps) != fps && logs++ < 20)
    std::fprintf(stderr, "[ngpu] limite d'images : %ld images/s (%s ; 0 : aucune)\n", fps,
                 forced >= 0 ? "DASH_NGPU_FPS" : g_title_fps.load() ? "cadence du titre" : "par defaut");
  if (fps <= 0) return;
  thread_local std::chrono::steady_clock::time_point next;
  const auto now = std::chrono::steady_clock::now();
  if (next > now) {
    if (while_waiting) while_waiting(arg, next);
    std::this_thread::sleep_until(next);
  } else {
    next = now;
  }
  next += std::chrono::nanoseconds(1000000000 / fps);
}

}  // namespace ngpu
