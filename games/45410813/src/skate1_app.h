// SPDX-License-Identifier: GPL-3.0-or-later
// Repris de Skate1Native (Kurtisone/Skate1Recompiled, GPL-3.0, commit 81805f51), recette XenonDash 45410813.
// skate1 - Runtime Recompiled Project
//
// Customize your app by overriding virtual hooks from runtime::RuntimeApp.

#pragma once

#include <runtime/cvar.h>
#include <runtime/filesystem.h>
#include <runtime/perf/counter.h>
#include <runtime/rt_app.h>

#ifdef RUNTIME_ENABLE_PERF_COUNTERS
RTCVAR_DECLARE(std::string, perf_log_csv);
#endif

#ifdef XD_NATIVE_GPU
#include "xd_front.h"
#endif
#include "pause_settings.h"
#include "quit_menu.h"

class Skate1App : public runtime::RuntimeApp {
 public:
  using runtime::RuntimeApp::RuntimeApp;

  static std::unique_ptr<runtime::ui::WindowedApp> Create(
      runtime::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<Skate1App>(new Skate1App(ctx, "skate1",
        skate1_PPCImageConfig));
  }

  // Override virtual hooks for customization:
  // Profiling builds (TRACY=1 / PERF=1 tools/steamdeck/build.sh): the runtime's
  // Tracy client has a manual lifetime and nothing in the runtime starts it, nor
  // opens the perf_log_csv per-frame counter log.
  void OnPostInitLogging() override {
    runtime::perf::Profiler::Startup();
#ifdef RUNTIME_ENABLE_PERF_COUNTERS
    runtime::perf::SetCsvLogPath(RTCVAR_GET(perf_log_csv));
#endif
  }
#ifdef XD_NATIVE_GPU
  // Rendu natif (ngpu_core) : aucun plugin GPU, le D3D invite est remplace (recette 45410813, d3d_profile.toml).
  void OnPreSetup(runtime::RuntimeConfig& config) override { config.gpu_plugin.clear(); }
#endif
  // void OnLoadXexImage(std::string& xex_image) override {}
  void OnPostSetup() override {
    SetMainMenuQuitHandler([this] {
      app_context().CallInUIThreadDeferred([this] {
        if (window()) window()->RequestClose();
      });
    });
    SetPauseSettingsSource([this] { return MakeVideoSettings(); });
#ifdef XD_NATIVE_GPU
    XdFrontStart(runtime());
#endif
  }
  // void OnCreateDialogs(runtime::ui::ImGuiDrawer* drawer) override {}
  // void OnShutdown() override {}
  // Portable layout: a relative (or missing) game_data_root resolves next to
  // the exe instead of the working directory, and a portable.txt beside the
  // exe keeps saves and caches in the exe folder too. The app root is the
  // exe folder on desktop and the app's external files folder on Android.
  void OnConfigurePaths(runtime::PathConfig& paths) override {
    const auto exe_dir = runtime::filesystem::GetAppRootFolder();
    if (paths.game_data_root.empty()) paths.game_data_root = exe_dir / "game";
    if (paths.game_data_root.is_relative())
      paths.game_data_root = exe_dir / paths.game_data_root;
    if (std::filesystem::exists(exe_dir / "portable.txt")) {
      paths.user_data_root = exe_dir / "userdata";
      paths.cache_root = paths.user_data_root / "cache";
    }
  }
};
