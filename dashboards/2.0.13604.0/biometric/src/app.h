// biometric 2.0.13604 - BiometricSetup.xex (titre 584D07D7) : tout le comportement est dans xenondash::DashAppBase (même runtime que dash).
#pragma once

#include <cstdlib>

#include <biometric13604.h>  // native_gpu/profiles : plages du code NUI lié dans le titre

#include "dash_app_base.h"
#include "dash_launch.h"

void RegisterRecompiledModules(runtime::system::KernelState*);  // ../avatar/src/module_registry.cpp
namespace dash::kinect_hle {
void AddNuiCallerRange(uint32_t lo, uint32_t hi);  // common/src/kernel_kinect.cpp
}

class BiometricApp : public xenondash::DashAppBase {
 public:
  using xenondash::DashAppBase::DashAppBase;

  // Lu dans la partition système étendue du dossier de données (aucune copie) : game:\SystemExtPartition\20352400\BiometricSetup.xex.
  static std::unique_ptr<runtime::ui::WindowedApp> Create(runtime::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<BiometricApp>(
        new BiometricApp(ctx, "biometric", PPCImageConfig, "SystemExtPartition\\20352400\\BiometricSetup.xex"));
  }

  void OnPostSetup() override {
    // Le registre des modules (xam, hud, XUI) est celui du Dashboard, enregistré avant le chargement de XAM.
    RegisterRecompiledModules(runtime()->kernel_state());
    // Cache de shaders du titre (le Dashboard exporte DASH_NGPU_SHADERS=<données>/shaders/dash dans l'environnement hérité).
    setenv("DASH_NGPU_SHADERS", (game_data_root() / "shaders" / "biometric").string().c_str(), 1);
    // Titre natif sous le superviseur : XamLoaderLaunchTitleEx(NULL) = retour au Dashboard (common/src/dash_launch.cpp).
    dash::launch::SetChildMode(true);
    // Le runtime NUI est lié dans le titre : ses appels à la caméra reçoivent les réponses faites à dashnui.xex, pas celles de XAM.
    for (const auto& r : ngpu_profile::kNuiRanges) dash::kinect_hle::AddNuiCallerRange(r.lo, r.hi);
    // La session du Dashboard (comptes, données de lancement 'EPIX') est restaurée par DashAppBase::OnPostSetup.
    xenondash::DashAppBase::OnPostSetup();
  }

  // Rendu natif (native_gpu/, profil biometric13604) : pas de plugin GPU Xenos.
  void OnPreSetup(runtime::RuntimeConfig& config) override {
    xenondash::DashAppBase::OnPreSetup(config);
    if (!std::getenv("DASH_NGPU_DISABLE")) config.gpu_plugin.clear();
  }
};
