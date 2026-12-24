// xenondash common - hôte de XAM recompilé (voir dash_xam_host.h).

#include "dash_xam_host.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/logging.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xex_module.h>

#include "dash_xam_redirect.h"
#include "dash_xam_runtime.h"

namespace dash::xamhost {

namespace fs = std::filesystem;

namespace {
std::mutex g_init_mutex;
std::condition_variable g_init_cv;
bool g_init_expected = false;  // XAM chargé avec son point d'entrée
bool g_init_done = false;
}  // namespace

void TitleInitDone() {
  std::lock_guard lock(g_init_mutex);
  g_init_done = true;
  g_init_cv.notify_all();
}

void WaitTitleInit() {
  std::unique_lock lock(g_init_mutex);
  if (!g_init_expected || g_init_done) return;
  const auto t0 = std::chrono::steady_clock::now();
  const bool done = g_init_cv.wait_for(lock, std::chrono::seconds(30), [] { return g_init_done; });
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  if (done)
    RTLOG_INFO("[xamhost] initialisation du titre par XAM attendue {} ms", ms);
  else
    RTLOG_ERROR("[xamhost] XAM n'a pas initialisé le titre après {} ms : titre démarré quand même", ms);
}

uint32_t XexVersion(const fs::path& xex) {
  // En-tête XEX2 : « XEX2 », +0x14 nombre d'en-têtes optionnels, puis paires (clé, valeur) de 8 octets à partir de +0x18. L'en-tête
  // d'exécution (clé 0x00040006) est à l'adresse donnée par la valeur ; son champ version est à +4.
  std::ifstream in(xex, std::ios::binary);
  std::vector<uint8_t> h(0x4000);
  if (!in.read(reinterpret_cast<char*>(h.data()), std::streamsize(h.size())) && in.gcount() < 0x100) return 0;
  h.resize(size_t(in.gcount()));
  auto be32 = [&](size_t o) -> uint32_t {
    return o + 4 <= h.size() ? uint32_t(h[o]) << 24 | uint32_t(h[o + 1]) << 16 | uint32_t(h[o + 2]) << 8 | h[o + 3] : 0;
  };
  if (std::memcmp(h.data(), "XEX2", 4) != 0) return 0;
  const uint32_t count = be32(0x14);
  for (uint32_t i = 0; i < count && i < 64; ++i) {
    if (be32(0x18 + 8 * i) == 0x00040006u) return be32(be32(0x18 + 8 * i + 4) + 4);
  }
  return 0;
}

bool Start(runtime::Runtime* runtime, const Options& o) {
  const char* module_env = std::getenv("DASH_XAM_MODULE");
  if (!module_env) return false;
  auto* ks = runtime->kernel_state();
  if (!ks->FindRecompiledModule("xam.xex")) {
    RTLOG_WARN("[xamhost] DASH_XAM_MODULE défini mais aucun module xam.xex enregistré : XAM recompilé non chargé");
    return false;
  }
  auto* vfs = runtime->file_system();
  uint32_t kernel_version = 0;
  if (o.title) {
    dash::xamrt::SetTitleMode(true);
    dash::xamrt::SetDataRoot(o.data_root);
    dash::xamrt::MountTitleDevices(vfs, o.data_root, o.game_root);
    kernel_version = XexVersion(o.data_root / "flash" / "dash.xex");
    if (!kernel_version) RTLOG_WARN("[xamhost] version du Dashboard illisible ({}) : XboxKrnlVersion du jeu", (o.data_root / "flash" / "dash.xex").string());
  } else {
    dash::xamrt::MountXamDevices(vfs);
    dash::xamrt::MountSystemExtPartition(vfs, o.data_root / "SystemExtPartition");
  }
  dash::xamrt::FixKernelVariables(ks, runtime->export_resolver(), kernel_version);
  // DASH_XAM_MODULE=1 : chargement seul ; =2 : + point d'entrée (DllMain/DLL_PROCESS_ATTACH) sur un fil invité.
  const bool run_entry = std::string_view(module_env) == "2";
  auto* resolver = runtime->export_resolver();
  {
    std::lock_guard lock(g_init_mutex);
    g_init_expected = run_entry;
  }
  const bool title = o.title;
  auto load = [ks, resolver, run_entry, title]() {
    // DASH_XAM_ALT=<nom> : charger un AUTRE module que xam.xex. Expérience contrôlée pour savoir si c'est le chargement (la machinerie)
    // ou XAM (son contenu) qui coupe l'affichage : si n'importe quel module produit le même effet, le coupable est la machinerie.
    std::string module_path = std::string(dash::xamrt::ModulePrefix()) + "\\xam.xex";
    if (const char* alt = std::getenv("DASH_XAM_ALT"); alt && *alt) module_path = std::string(dash::xamrt::ModulePrefix()) + "\\" + alt;
    auto xam = ks->LoadUserModule(module_path, run_entry);
    RTLOG_INFO("[dash] module xam.xex recompilé ({}) : {}", module_path, xam ? "chargé" : "ÉCHEC");
    if (xam) dash::xamrt::SetXamImageRange(xam->xex_module()->base_address(), xam->xex_module()->image_size());
    if (!xam && title) {
      // Sans XAM le jeu tourne (image, son) mais ne reçoit plus aucune commande : sortir, le superviseur relance le Dashboard.
      RTLOG_ERROR("[xamhost] mode titre : XAM non chargé, jeu arrêté (retour au Dashboard)");
      runtime::FlushLogging();
      std::_Exit(3);
    }
    if (!xam) TitleInitDone();  // pas de XAM : aucune initialisation du titre à attendre
    // Palier E : redirection des imports XAM (DASH_XAM_REDIRECT ; en mode titre, tous), voir dash_xam_redirect.h.
    dash::xamredir::Configure(ks, resolver, xam.get());
    return 0;
  };
  // Chargement ASYNCHRONE : le faire sur le fil principal et avant le premier dessin bloquait le Dashboard (aucun appel D3D -> aucun
  // périphérique Vulkan -> écran noir, voir docs/xam_recompile.md). XAM s'installe pendant que la boucle de rendu démarre ; en mode
  // titre, les appels du jeu à XAM attendent sa liaison. DASH_XAM_SYNC=1 rétablit le chargement synchrone (diagnostic).
  if (std::getenv("DASH_XAM_SYNC")) {
    if (run_entry) {
      dash::xamrt::RunInSystemProcess(ks, load);
    } else {
      load();
    }
  } else {
    dash::xamrt::RunInSystemProcessAsync(ks, load);
  }
  return true;
}

}  // namespace dash::xamhost
