// dash - voir dash_title_swap.h.
#include "dash_title_swap.h"

#include <dlfcn.h>
#include <malloc.h>
#include <unistd.h>

#include <filesystem>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <runtime/logging.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xmemory.h>
#include <runtime/system/xthread.h>

#include "dash_launch.h"
#include "dash_xam_redirect.h"
#include "kernel_audio_guard.h"

namespace dash::media {
void ReleaseTitle() __attribute__((weak));  // dash_media_player.cpp (13604 seul) : arrête la lecture en cours
}  // namespace dash::media

namespace ngpu {
// Façade de rendu du titre (native_gpu) ; faible : les variantes sans rendu natif lient common sans elle.
void ResetTitle() __attribute__((weak));
}  // namespace ngpu

namespace dash::titleswap {
namespace {

// Octets réservés dans chaque tas invité : ce qu'un titre laisse derrière lui.
void LogGuestHeaps(const char* when) {
  auto* memory = RT_KERNEL_STATE()->memory();
  std::string line;
  for (uint32_t base : {0x00000000u, 0x40000000u, 0x80000000u, 0x90000000u, 0xA0000000u, 0xC0000000u, 0xE0000000u}) {
    if (auto* heap = memory->LookupHeap(base)) {
      line += fmt::format(" {:08X}={}", base, (uint64_t(heap->reserved_page_count()) * heap->page_size()) >> 20);
    }
  }
  RTLOG_INFO("[titre] tas invités réservés (Mo) {} :{}", when, line);
}

std::atomic<Title> g_current{Title::Dashboard};
// Bascule demandée par un fil système (indice de Title, -1 : aucune) et son instant.
std::atomic<int> g_pending{-1};
std::atomic<int64_t> g_pending_ms{0};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
bool g_editor_registered = false;

constexpr const char* kEditorPath = "game:\\SystemExtPartition\\20352400\\AvatarEditor.xex";
constexpr const char* kDashPath = "game:\\dash.xex";
constexpr const char* kEditorLib = "libdash_avatar.so";

std::filesystem::path SelfDir() {
  std::error_code ec;
  return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
}

// Façade de rendu du titre qui s'en va. Dashboard : celle de l'exécutable. Éditeur : celle de sa bibliothèque (liée à part : mêmes
// noms de symboles, autres adresses), retrouvée sans la recharger.
void ResetRender(Title from) {
  if (from == Title::Dashboard) {
    if (ngpu::ResetTitle) ngpu::ResetTitle();
    return;
  }
  void* lib = dlopen(kEditorLib, RTLD_NOLOAD | RTLD_LAZY);
  if (!lib) lib = dlopen((SelfDir() / kEditorLib).c_str(), RTLD_NOLOAD | RTLD_LAZY);
  if (auto fn = lib ? reinterpret_cast<void (*)()>(dlsym(lib, "XdAvatar_ResetTitle")) : nullptr) {
    fn();
  } else {
    RTLOG_ERROR("[titre] XdAvatar_ResetTitle introuvable : façade de l'éditeur non remise à zéro");
  }
  if (lib) dlclose(lib);
}

// Cache de shaders du titre : <données>/shaders/dash pour le Dashboard, .../avatar pour l'éditeur (dash_app_base.cpp / avatar).
void SetShaderDir(Title t) {
  const char* cur = std::getenv("DASH_NGPU_SHADERS");
  std::string dir = cur && *cur ? cur : "shaders/dash";
  for (const char* name : {"dash", "avatar"}) {
    const std::string tail = name;
    if (dir.size() >= tail.size() && dir.compare(dir.size() - tail.size(), tail.size(), tail) == 0) {
      dir.erase(dir.size() - tail.size());
      break;
    }
  }
  setenv("DASH_NGPU_SHADERS", (dir + (t == Title::AvatarEditor ? "avatar" : "dash")).c_str(), 1);
}

void Swap(runtime::system::KernelState* ks, Title next) {
  const Title prev = g_current.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));  // le fil appelant s'est terminé
  LogGuestHeaps("avant l'arrêt");
  ks->TerminateTitleThreads();
  RTLOG_INFO("[titre] clients audio du titre désinscrits : {}", dash::audioguard::UnregisterTitleClients());

  static runtime::system::object_ref<runtime::system::XHostThread> notify;
  auto done = std::make_shared<std::atomic<bool>>(false);  // partagé : l'attente ci-dessous est bornée, le fil peut finir après elle
  notify.reset(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks, done] {
    // XAM 13604 : 81872078 est son arrêt COMPLET (il détruit ses tas, que seul son point d'entrée recrée), pas un nettoyage
    // de fin de titre : appelé, XAM plante ensuite dans son allocateur (mesuré le 12/12).
    ks->RunTitleTerminateNotifications({0x81872078});
    // Cet arrêt complet était le seul à éteindre les avatars : sans XamAvatarShutdown, le XamAvatarInitialize du titre
    // suivant échoue (8000FFFF) et l'avatar reste en silhouette une relance sur deux.
    auto* ts = runtime::exec::ThreadState::Get();
    PPCContext ctx = *ts->context();
    ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
    dash::xamredir::CallXamExport("XamAvatarShutdown", ctx, ks->memory()->virtual_membase());
    done->store(true);
    return 0;
  }));
  notify->Create();
  for (int i = 0; i < 100 && !done->load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
  if (!done->load()) RTLOG_WARN("[titre] notifications de fin de titre toujours en cours après 5 s : bascule poursuivie");

  // Modules chargés par le titre lui-même (SystemExtPartition : livepack, dash.ExtraAVCodecs…) : leurs données statiques gardent des
  // pointeurs dans les arènes du titre, libérées ci-dessous. Le titre suivant (ou le Dashboard rechargé) les retrouvait chargés
  // (`XdfLoadXexFromCache` rend le même module) et lisait ces pointeurs périmés. Déchargés ici, rechargés à neuf à la demande.
  // XAM et hud (Partition1) restent : ils appartiennent à la console, pas au titre.
  {
    auto current = ks->GetExecutableModule();
    auto modules = ks->UserModulesSnapshot();
    std::erase_if(modules, [&](const auto& m) { return m.get() == current.get() || m->path().find("SystemExtPartition") == std::string::npos; });
    // Ce que l'hôte garde pour le titre (rappels à une adresse de ses images) est libéré avant que leur code disparaisse.
    std::vector<std::pair<uint32_t, uint32_t>> images{{current->xex_module()->base_address(), current->xex_module()->image_size()}};
    for (const auto& m : modules) images.emplace_back(m->xex_module()->base_address(), m->xex_module()->image_size());
    const Owned owned = [&images](uint32_t a) {
      return std::any_of(images.begin(), images.end(), [a](const auto& i) { return a - i.first < i.second; });
    };
    uint8_t* base = ks->memory()->virtual_membase();
    if (dash::media::ReleaseTitle) dash::media::ReleaseTitle();
    dash::kinect_hle::ReleaseTitleRegistrations(base, owned);
    dash::timers::ReleaseTitleTimers(base, owned);
    for (auto& m : modules) {
      RTLOG_INFO("[titre] module du titre déchargé : {}", m->name());
      ks->UnloadUserModule(m, false);
    }
  }
  ResetRender(prev);
  RTLOG_INFO("[titre] mémoire console rendue : {} Mo", ks->ReleaseTitleAllocations() >> 20);
  const auto used = mallinfo2();
  malloc_trim(0);  // rend au système ce que le titre a libéré
  RTLOG_INFO("[titre] allocateur hôte : {} Mo utilisés, {} Mo libres gardés", (used.uordblks + used.hblkhd) >> 20, used.fordblks >> 20);
  auto* runtime = runtime::Runtime::instance();
  std::string path;
  {
    auto old = ks->GetExecutableModule();
    path = old->path();
    if (prev == Title::AvatarEditor) ks->UnloadUserModule(old, false);  // module recompilé : table, bibliothèque
    else old->ReleaseHandle();                                          // dash.xex n'est pas dans user_modules_ : sa poignée le retient
    // Dernière référence au module sortant (celle du noyau) : l'image XEX n'est libérée qu'à sa destruction ; sans cela l'image de
    // l'éditeur (54 Mo) occupe encore [0x92000000, 0x9541C000) quand le Dashboard se recharge.
    ks->SetExecutableModule(nullptr);
  }
  // Le Dashboard (code dans l'exécutable, enregistré par Runtime::Setup) cède sa table de fonctions : l'éditeur occupe la même base.
  if (prev == Title::Dashboard && !runtime->DetachEntryImage()) RTLOG_ERROR("[titre] table de fonctions du Dashboard non démontée");
  LogGuestHeaps("image déchargée");

  runtime::X_STATUS status;
  if (next == Title::AvatarEditor) {
    if (!g_editor_registered) {
      ks->RegisterRecompiledModule("AvatarEditor.xex", kEditorPath, "dash_avatar");
      g_editor_registered = true;
    }
    SetShaderDir(Title::AvatarEditor);
    dash::launch::SetChildMode(true);  // XamLoaderLaunchTitleEx(NULL) = retour au Dashboard (dash_launch.cpp)
    status = runtime->LoadRecompiledTitle(kEditorPath);
  } else {
    if (!runtime->AttachEntryImage()) RTLOG_ERROR("[titre] table de fonctions du Dashboard non rétablie");
    SetShaderDir(Title::Dashboard);
    dash::launch::SetChildMode(false);
    status = runtime->LoadXexImage(kDashPath);
  }
  auto main = XSUCCEEDED(status) ? runtime->PrepareModuleLaunch() : nullptr;
  if (main) g_current = next;
  RTLOG_INFO("[titre] {} -> {} rechargé : 0x{:08X}, fil principal {}", path, next == Title::AvatarEditor ? "éditeur d'avatar" : "Dashboard",
              uint32_t(status), main ? "créé" : "REFUSÉ");
  if (main) main->Resume();
  // Le titre qui démarre alloue puis libère beaucoup (décodage, pipelines) : sans second malloc_trim, ces pages libres des
  // arènes de l'allocateur restent résidentes (RSS anonyme +50…100 Mo par aller-retour, mesuré le 17/12).
  std::thread([] {
    for (int s : {20, 25}) {
      std::this_thread::sleep_for(std::chrono::seconds(s));
      malloc_trim(0);
    }
  }).detach();
  runtime::FlushLogging();
}

}  // namespace

bool Enabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_TITLE_SWAP");
    return !e || *e != '0';  // actif par défaut ; DASH_TITLE_SWAP=0 : éditeur dans un processus séparé
  }();
  return on;
}

Title Current() { return g_current.load(); }

bool EditorAvailable() {
  std::error_code ec;
  auto* runtime = runtime::Runtime::instance();
  // Un jeu (mode titre) lie ce code mais n'a pas AvatarEditor.xex sous ses données : il n'est jamais remplacé par l'éditeur.
  const auto lib = SelfDir() / kEditorLib;
  const bool lib_ok = std::filesystem::exists(lib, ec);
  const auto xex = runtime ? runtime->game_data_root() / "SystemExtPartition" / "20352400" / "AvatarEditor.xex" : std::filesystem::path();
  const bool xex_ok = runtime && std::filesystem::exists(xex, ec);
  if (!lib_ok || !xex_ok)
    RTLOG_WARN("[titre] éditeur en processus indisponible : {} {}, {} {}", lib.string(), lib_ok ? "présente" : "ABSENTE", xex.string(),
                xex_ok ? "présent" : "ABSENT");
  return lib_ok && xex_ok;
}

void SwitchTo(Title next) {
  auto* self = runtime::system::XThread::GetCurrentThread();
  // Fil d'interface de XAM (résident) : le terminer figeait le Guide sur un panneau blanc sans retour, et le fil principal du
  // titre, qui ne passe par aucune attente dans sa boucle de rendu, ne s'arrêtait pas sous la bascule.
  if (self->guest_object<runtime::system::X_KTHREAD>()->process_type == runtime::system::X_PROCTYPE_SYSTEM) {
    RTLOG_INFO("[titre] bascule demandée par un fil système : remise au fil principal du titre");
    g_pending_ms.store(NowMs());
    g_pending.store(static_cast<int>(next));
    return;
  }
  auto* ks = RT_KERNEL_STATE();
  ks->set_keep_alive_after_title();
  std::thread(Swap, ks, next).detach();
  self->Exit(0);
  std::abort();  // Exit ne revient pas
}

void RunPending() {
  const int next = g_pending.load();
  if (next < 0) return;
  auto* self = runtime::system::XThread::GetCurrentThread();
  if (!self || !self->main_thread()) return;
  // L'appelant ferme son écran après le retour : 1 s, puis XAM est fermé d'ici (le HUD résident couvrirait l'autre titre) ;
  // 5 s au plus.
  static bool closed = false;
  const int64_t age = NowMs() - g_pending_ms.load();
  if (dash::xamredir::XamSceneShown() && age < 5000) {
    if (age >= 1000 && !closed) closed = dash::xamredir::CloseXamScenes();
    return;
  }
  closed = false;
  g_pending.store(-1);
  SwitchTo(static_cast<Title>(next));
}

}  // namespace dash::titleswap

// Seuil mmap fixe : le seuil dynamique de glibc monte à chaque gros bloc libéré, les tampons suivants (décodage, pipelines d'un titre)
// viennent alors des arènes et les fragmentent : anon 128→200 Mo sur 6 swaps, contre 114→151 Mo (mesuré 18/12). Une variable
// MALLOC_MMAP_THRESHOLD_ de l'utilisateur prime.
__attribute__((constructor)) static void FixMmapThreshold() {
  if (!getenv("MALLOC_MMAP_THRESHOLD_")) mallopt(M_MMAP_THRESHOLD, 1 << 20);
}
