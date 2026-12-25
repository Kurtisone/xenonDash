// Limite d'images des jeux recompilés, appelée par les façades à chaque image (docs/ngpu_core.md).
#pragma once

#include <chrono>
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

// DASH_NGPU_FPS=<n> impose une limite (pose par le Dashboard selon le reglage du joueur), 0 la retire ; sans elle 60, aucune pour un
// titre Kinect. Pas de dette d'images rapides apres un ralentissement.
inline void PaceSwap() {
  static const long fps = [] {
    if (const char* e = std::getenv("DASH_NGPU_FPS")) {
      std::fprintf(stderr, "[ngpu] limite d'images : %s images/s (DASH_NGPU_FPS)\n", e);
      return std::atol(e);
    }
    const bool kinect = TitleUsesKinect();
    std::fprintf(stderr, "[ngpu] limite d'images : %s\n", kinect ? "aucune (titre Kinect)" : "60 images/s");
    return kinect ? 0l : 60l;
  }();
  if (fps <= 0) return;
  thread_local std::chrono::steady_clock::time_point next;
  const auto now = std::chrono::steady_clock::now();
  if (next > now) std::this_thread::sleep_until(next); else next = now;
  next += std::chrono::nanoseconds(1000000000 / fps);
}

}  // namespace ngpu
