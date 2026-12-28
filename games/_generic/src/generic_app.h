// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - application minimale d'un jeu recompile en mode generique : aucun crochet propre au jeu, rendu natif par ngpu_core
// (aucun plugin GPU), chemins portables comme les recettes (jeu a cote de l'executable ou game_data_root absolu).
// XD_XAM (tools/recipe_build.py) : XAM 13604 recompile est charge dans le processus du jeu (games/_generic/xam/xam_title_host.cpp).
#pragma once

#include <filesystem>
#include <string>

#include <runtime/cvar.h>
#include <runtime/filesystem.h>
#include <runtime/rt_app.h>
#include <runtime/system/kernel_state.h>
#include <runtime/ui/window.h>

#include "pm4_gpu.h"
#include "xd_front.h"

#ifdef XD_XAM
void XdXamPreSetup();
void XdXamStart(runtime::Runtime* runtime, const std::filesystem::path& game_root);
#endif

class GenericApp : public runtime::RuntimeApp {
 public:
  using runtime::RuntimeApp::RuntimeApp;

  static std::unique_ptr<runtime::ui::WindowedApp> Create(runtime::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<GenericApp>(new GenericApp(ctx, "xdgame", xdgame_PPCImageConfig));
  }

  // Rendu natif (zero emulation) : le D3D invite est remplace par les crochets de la facade, ou, quand ses fonctions ne sont pas
  // reconnues (mode PM4), le GPU est repris a sa frontiere materielle comme le noyau (pm4_gpu.cpp). Aucun plugin GPU.
  void OnPreSetup(runtime::RuntimeConfig& config) override {
    // Flux de commandes (XD_GPU_SINK=1) : le plugin xenos execute le processeur de commandes, le dessin passe par le NativeCommandSink.
    if (XdFrontWantsCommandSink()) config.gpu_plugin = "xenos";
    else config.gpu_plugin.clear();
    if (XdFrontPm4Mode() && !XdFrontWantsCommandSink()) config.graphics = ngpu::CreateNativeGuestGpu();
#ifdef XD_XAM
    XdXamPreSetup();
#endif
  }
  // Titre de la fenetre : nom du jeu (ressource XDBF du XEX, langue par defaut du titre) au lieu du nom interne « xdgame ».
  std::string GetWindowTitle() const override { return game_title_.empty() ? runtime::RuntimeApp::GetWindowTitle() : game_title_; }

  void OnPostSetup() override {
    if (runtime() && runtime()->kernel_state()) {
      const auto db = runtime()->kernel_state()->title_xdbf();
      if (db.is_valid()) game_title_ = db.title();
      if (!game_title_.empty() && window()) window()->SetTitle(game_title_);
    }
    XdFrontStart(runtime());
#ifdef XD_XAM
    XdXamStart(runtime(), game_data_root());
#endif
  }

  void OnConfigurePaths(runtime::PathConfig& paths) override {
    const auto exe_dir = runtime::filesystem::GetAppRootFolder();
    if (paths.game_data_root.empty()) paths.game_data_root = exe_dir / "game";
    if (paths.game_data_root.is_relative()) paths.game_data_root = exe_dir / paths.game_data_root;
    if (std::filesystem::exists(exe_dir / "portable.txt")) {
      paths.user_data_root = exe_dir / "userdata";
      paths.cache_root = paths.user_data_root / "cache";
    }
  }

 private:
  std::string game_title_;
};
