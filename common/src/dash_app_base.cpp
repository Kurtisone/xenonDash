// xenondash common - logique applicative partagée (voir dash_app_base.h).

#include "dash_app_base.h"

#include <cstdlib>
#include <string>
#include <cstring>
#include <filesystem>

#include <runtime/cvar.h>
#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/input/input_system.h>
#include <runtime/logging.h>
#include <runtime/memory.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xex_module.h>
#include "dash_flash_patch.h"
#include <runtime/system/xthread.h>
#include <string_view>
#include <runtime/system/user_module.h>

#include <runtime/ui/keybinds.h>

#include "dash_guide_actions.h"
#include "dash_input.h"
#include "dash_title_swap.h"
#include "dash_session.h"
#include "dash_launch.h"
#include "dash_xam_host.h"
#include "dash_xam_redirect.h"
#include "dash_xam_runtime.h"
#include "null_audio.h"

namespace dash::profile {
void ApplyProfileSettings();
}
namespace dash::disc {
void Init();
}
namespace dash::testpads {
void Init();  // manettes SDL virtuelles de test (DASH_TEST_PAD_FIFO), sans effet sinon
}
namespace dash::hudui {
void Init(runtime::system::KernelState* ks);
}  // namespace dash::hudui

namespace xenondash {

// DASH_AUDIO=nop : backend audio silencieux (machine sans carte son, voir null_audio.h). Sans moteur audio,
// le Dashboard désenregistre la classe XUI XuiSoundXAudio et ses scènes ne chargent plus.
void DashAppBase::OnPreSetup(runtime::RuntimeConfig& config) {
  // Sans émulation GPU, rien ne s'affiche : xenos par défaut (--gpu_plugin=... reste prioritaire).
  if (config.gpu_plugin.empty()) config.gpu_plugin = "xenos";
  // Clavier → manette avec une disposition adaptée au Dashboard (voir dash_input.h).
  dash::input::ApplyDashKeyboardLayout();
  dash::input::ApplyDashGuideButton();
  // XAM recompilé écrit ses paquets de contenu (profils : Content\<XUID>\FFFE07D1\00010000\...) sur
  // \Device\Harddisk0\Partition1, c'est-à-dire dans <game_data_root> : la racine du jeu doit être inscriptible.
  if (std::getenv("DASH_XAM_MODULE")) RTCVAR_SET(allow_game_relative_writes, true);
  const char* audio = std::getenv("DASH_AUDIO");
  if (audio && std::strcmp(audio, "nop") == 0) {
    config.audio_factory = RT_AUDIO_BACKEND(dash::audio::NullAudioSystem);
  }
}

// Le Dashboard n'est pas un jeu : son exécutable s'appelle dash.xex (ou autre selon la version).
void DashAppBase::OnLoadXexImage(std::string& xex_image) {
  xex_image = "game:\\" + xex_name_;
}

namespace {
// Shaders SPIR-V du rendu natif (native_gpu/) : <game_data_root>/shaders/{dash,hud} par défaut. DASH_NGPU_SHADERS et
// DASH_HUD_SHADERS, si elles sont définies, restent prioritaires.
void SetDefaultShaderDirs(const std::filesystem::path& data_root) {
  const std::pair<const char*, const char*> vars[] = {{"DASH_NGPU_SHADERS", "dash"}, {"DASH_HUD_SHADERS", "hud"}};
  for (const auto& [var, sub] : vars) {
    const char* e = std::getenv(var);
    if (e && *e) continue;
    const std::string dir = (data_root / "shaders" / sub).string();
#ifdef _WIN32
    _putenv_s(var, dir.c_str());
#else
    setenv(var, dir.c_str(), 1);
#endif
  }
}
}  // namespace

// La flash de la console (\SystemRoot, alias media:/dashmedia:) : polices .xtt, shrdres.xzp, xam.xex...
// Montée en lecture seule depuis <game_data_root>/flash, à remplir avec le contenu extrait du dump NAND.
void DashAppBase::OnPostSetup() {
  SetDefaultShaderDirs(game_data_root());
  // Dashboard Metro (17559) : les ressources XEX (dashlua...) sont des pages « lecture seule » de l'image, mais le
  // Dashboard y écrit (sur console ces pages sont accessibles en écriture) : tout l'exécutable passe en lecture/écriture
  // (le code n'est pas concerné : il est recompilé).
  if (auto mod = runtime()->kernel_state()->GetExecutableModule()) {
    if (auto* xex = mod->xex_module()) {
      uint32_t base = xex->base_address(), size = xex->image_size();
      if (auto* heap = runtime()->memory()->LookupHeap(base)) {
        heap->Protect(base, size, runtime::memory::kMemoryProtectRead | runtime::memory::kMemoryProtectWrite);
      }
      // Libellés du mode de fenêtre à la place de « Reference Levels » (ressources intégrées à l'image : dash_flash_patch.cpp).
      if (!std::getenv("DASH_NO_WINDOW_MODE_ROW"))
        dash::xamrt::PatchResidentArchives(runtime()->memory()->virtual_membase(), base, size);
    }
  }
  dash::xamrt::InstallWindowModePersistence();
  // Réglages du profil du HLE (carte joueur : Gamerscore, zone, réputation). En mode profil XAM (DASH_PROFILE_MODE=xam, palier N4),
  // XAM recompilé les sert lui-même (dash_xam_redirect.cpp) : ceux-ci ne servent alors que sous DASH_XAM_NOREDIRECT.
  dash::profile::ApplyProfileSettings();
  dash::launch::Init();
  runtime::ui::RegisterBind("bind_rescan_games", "F6", "Rescan the games folder", [] { dash::launch::RescanLibrary(false); });
  dash::disc::Init();
  dash::testpads::Init();
  dash::guide::Attach();  // carte du joueur de la lame maison (diagnostic, DASH_GUIDE_LEGACY=1)
  // Palier N5 : progression de construction par les boîtes de message Xbox du HUD de XAM (rendu natif, sans
  // superposition ImGui). Les fenêtres ImGui ont été retirées : seul le HUD de XAM affiche la progression.
  if (dash::titleswap::Enabled()) runtime::system::XThread::EnableSlicedWaits();
  dash::hudui::Init(runtime()->kernel_state());
  // La flash (\SystemRoot, \Device\Flash) est montée avant XAM : son point d'entrée lit ces chemins.
  dash::xamrt::MountFlash(runtime()->file_system(), game_data_root() / "flash");
  // XAM recompilé comme module Runtime (voir docs/technique.md, « Recompiled XAM ») : hôte partagé avec les jeux (dash_xam_host.h).
  // Actif seulement si le projet déclare le module (`[[modules]]` dans dash_manifest.toml) ET si DASH_XAM_MODULE est défini.
  dash::xamhost::Start(runtime(), {.data_root = game_data_root(), .game_root = {}, .title = false});
  // Session léguée par le processus précédent (Dashboard -> éditeur d'avatar -> Dashboard) : après le lancement du chargement de XAM
  // (la connexion en dépend), avant le démarrage du titre : les comptes sont reconnectés quand le titre vérifie l'utilisateur.
  dash::session::Restore(runtime()->kernel_state());
  // Le titre ne démarre qu'après son initialisation par XAM, comme sur la console (sinon : XamAlloc dans un tas du titre pas encore créé).
  dash::xamhost::WaitTitleInit();
}

}  // namespace xenondash
