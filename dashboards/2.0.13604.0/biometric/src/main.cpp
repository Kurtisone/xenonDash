// biometric - troisième exécutable du Dashboard Kinect 13604 : BiometricSetup.xex recompilé (« Kinect ID »), mêmes modules XAM/HUD que dash.
#include <chrono>
#include <cstdlib>

#include <runtime/hook.h>
#include <runtime/logging.h>

#include "generated/biometric/biometric_init.h"

#include "app.h"
#include "dash_xam_redirect.h"

namespace dash::kinect_hle {
bool SensorPresent();
bool WaitXamReady(int timeout_ms);  // common/src/kernel_kinect.cpp
}

// Comme dash : XAM recompilé, son HUD et ses profils sont toujours actifs. Les imports du titre sont routés par biometric_xam_imports.cpp
// (tools/gen_title_xam_imports.py, voir CMakeLists.txt).
[[maybe_unused]] static const bool g_xam_defaults = [] {
  setenv("DASH_XAM_MODULE", "2", 0);
  setenv("DASH_PROFILE_MODE", "xam", 0);
  dash::xamredir::RouteNuiMessagesToXam();  // le NUI est lié au titre : ses services sont l'application 0xFE de XAM
  return true;
}();

// Entrée du titre (0x920DC5C0) : sur la console XAM et son capteur sont prêts avant le lancement d'un titre. Ici XAM est lié ~80 ms et son
// capteur prêt (état 12) ~6 s après le démarrage du processus, or le titre initialise le NUI une seule fois, aussitôt : le paquet NUIPACK
// (database.gmsodf) restait introuvable et aucun squelette n'était produit (mesuré le 23/12). Fil invité retenu : la fenêtre reste servie.
extern "C" void __imp__xstart(PPCContext& __restrict, uint8_t*);
RT_HOOK_RAW(xstart) {
  const auto t0 = std::chrono::steady_clock::now();
  const bool xam = dash::xamredir::WaitXam();
  const bool sensor = xam && dash::kinect_hle::SensorPresent() && dash::kinect_hle::WaitXamReady(20000);
  RTLOG_INFO("[dash] Kinect ID : entrée du titre retenue {} ms (XAM {}, capteur {})",
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(),
              xam ? "lié" : "NON lié", sensor ? "prêt" : "absent ou non prêt");
  __imp__xstart(ctx, base);
}

RT_DEFINE_APP(biometric, BiometricApp::Create)
