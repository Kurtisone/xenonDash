// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - démarrage de XAM 13604 recompilé dans le processus d'un jeu (mode titre, XD_XAM ; voir common/src/dash_xam_host.h).
//
// Le jeu est dans le lecteur de disque, la flash, le disque dur (profils, contenu) et la partition système étendue sont ceux du dossier de
// données du Dashboard Kinect (xam_data_root, défaut ${XDG_DATA_HOME:-~/.local/share}/xenondash/2.0.13604.0). Tous les imports
// xam.xex du jeu vont à XAM recompilé ; si XAM est indisponible, ils sont refusés (journal), jamais simulés par le HLE du runtime.
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include <runtime/cvar.h>
#include <runtime/filesystem.h>
#include <runtime/input/input_system.h>
#include <runtime/logging.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>

#include "dash_input.h"
#include "dash_launch.h"
#include "dash_session.h"
#include "dash_xam_hud_ui.h"
#include "dash_xam_host.h"
#include "dash_xam_runtime.h"

RTCVAR_DEFINE_STRING(xam_data_root, "", "XAM",
                      "Kinect Dashboard 13604 data folder (flash, hard disk, system extended partition) used by the recompiled XAM");

void XdRegisterXamModules(runtime::system::KernelState* kernel_state);  // xam_module_registry.cpp
namespace dash::testpads {
void Init();  // manettes SDL virtuelles de test (DASH_TEST_PAD_FIFO, common/src/dash_test_pads.cpp), sans effet sinon
}

namespace {
namespace fs = std::filesystem;

fs::path DefaultDataRoot() {
  if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return fs::path(x) / "xenondash" / "2.0.13604.0";
  const char* home = std::getenv("HOME");
  return fs::path(home ? home : ".") / ".local" / "share" / "xenondash" / "2.0.13604.0";
}

// Bouton Guide de n'importe quelle manette -> Guide de la console (le Dashboard le guette dans son rendu, dash_guide_front.cpp).
void WatchGuideButton(runtime::Runtime* runtime) {
  std::thread([runtime] {
    auto* input = static_cast<runtime::input::InputSystem*>(runtime->input_system());
    bool held[4] = {};
    while (input) {
      for (uint32_t user = 0; user < 4; ++user) {
        runtime::input::X_INPUT_STATE state{};
        const bool down = input->GetStateForUI(user, &state) == 0 && (uint16_t(state.gamepad.buttons) & 0x0400u);
        if (down && !held[user]) dash::hudui::RequestGuide(user);
        held[user] = down;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
  }).detach();
}
}  // namespace

// Avant la construction du runtime : XAM recompilé avec son point d'entrée et ses profils (comme le Dashboard, main.cpp de la variante
// -xam). Une valeur déjà posée reste prioritaire (diagnostic).
void XdXamPreSetup() {
  setenv("DASH_XAM_MODULE", "2", 0);
  setenv("DASH_PROFILE_MODE", "xam", 0);
  dash::input::ApplyDashGuideButton();  // le pilote SDL ignore le bouton Guide sinon
}

// Après la façade de rendu (XdFrontStart : liens D:/GAME:), avant le lancement du titre.
void XdXamStart(runtime::Runtime* runtime, const fs::path& game_root) {
  // Mode titre dès maintenant : même si XAM manque, ses imports sont refusés plutôt que servis par le HLE.
  dash::xamrt::SetTitleMode(true);
  fs::path data = RTCVAR_GET(xam_data_root);
  if (data.empty()) data = DefaultDataRoot();
  std::error_code ec;
  data = fs::absolute(data, ec);
  const fs::path exe_dir = runtime::filesystem::GetExecutableFolder();
  if (!fs::is_regular_file(data / "xam.xex") || !fs::is_regular_file(data / "flash" / "xam.xex")) {
    RTLOG_ERROR("[xamhost] mode titre : {} n'est pas un dossier de données du Dashboard 13604 (xam.xex, flash/xam.xex) : XAM recompilé "
                 "non chargé, les imports xam.xex du jeu seront REFUSÉS (réglage xam_data_root)",
                 data.string());
    return;
  }
  if (!fs::is_regular_file(exe_dir / "libdash_xam.so")) {
    RTLOG_ERROR("[xamhost] mode titre : libdash_xam.so absent de {} : XAM recompilé non chargé, les imports xam.xex du jeu seront REFUSÉS",
                 exe_dir.string());
    return;
  }
  auto* ks = runtime->kernel_state();
  XdRegisterXamModules(ks);
  dash::testpads::Init();
  // Shaders SPIR-V du HUD de XAM (native_gpu/src/hud_front.cpp) : ceux du Dashboard.
  setenv("DASH_HUD_SHADERS", (data / "shaders" / "hud").string().c_str(), 0);
  // Titre natif sous le superviseur : XamLoaderLaunchTitle(NULL) = retour au Dashboard (common/src/dash_launch.cpp).
  dash::launch::SetChildMode(true);
  if (!dash::xamhost::Start(runtime, {.data_root = data, .game_root = game_root, .title = true})) {
    RTLOG_ERROR("[xamhost] mode titre : XAM recompilé non démarré (DASH_XAM_MODULE absent ?) : imports xam.xex REFUSÉS");
    return;
  }
  RTLOG_INFO("[xamhost] mode titre : XAM 13604 recompilé en chargement (données {}, jeu {})", data.string(), game_root.string());
  // Session léguée par le Dashboard (comptes connectés, données de lancement) : après le lancement du chargement de XAM, avant le titre.
  dash::session::Restore(ks);
  dash::hudui::Init(ks);
  WatchGuideButton(runtime);
}
