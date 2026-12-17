// dash - voir dash_title_swap.h.
#include "dash_title_swap.h"

#include <malloc.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/user_module.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>

#include "dash_xam_redirect.h"

namespace ngpu {
// Façade de rendu du titre (native_gpu) ; faible : les variantes sans rendu natif lient common sans elle.
void ResetTitle() __attribute__((weak));
}  // namespace ngpu

namespace dash::titleswap {
namespace {

// Octets réservés dans chaque tas invité : ce qu'un titre laisse derrière lui.
void LogGuestHeaps(const char* when) {
  auto* memory = REX_KERNEL_STATE()->memory();
  std::string line;
  for (uint32_t base : {0x00000000u, 0x40000000u, 0x80000000u, 0x90000000u, 0xA0000000u, 0xC0000000u, 0xE0000000u}) {
    if (auto* heap = memory->LookupHeap(base)) {
      line += fmt::format(" {:08X}={}", base, (uint64_t(heap->reserved_page_count()) * heap->page_size()) >> 20);
    }
  }
  REXLOG_INFO("[titre] tas invités réservés (Mo) {} :{}", when, line);
}

void Swap(rex::system::KernelState* ks) {
  std::this_thread::sleep_for(std::chrono::milliseconds(500));  // le fil appelant s'est terminé
  LogGuestHeaps("avant l'arrêt");
  ks->TerminateTitleThreads();

  static rex::system::object_ref<rex::system::XHostThread> notify;
  std::atomic<bool> done{false};
  notify.reset(new rex::system::XHostThread(ks, 256 * 1024, 0, [ks, &done] {
    // XAM 13604 : 81872078 est son arrêt COMPLET (il détruit ses tas, que seul son point d'entrée recrée), pas un nettoyage
    // de fin de titre : appelé, XAM plante ensuite dans son allocateur (mesuré le 12/12).
    ks->RunTitleTerminateNotifications({0x81872078});
    // Cet arrêt complet était le seul à éteindre les avatars : sans XamAvatarShutdown, le XamAvatarInitialize du titre
    // suivant échoue (8000FFFF) et l'avatar reste en silhouette une relance sur deux.
    auto* ts = rex::runtime::ThreadState::Get();
    PPCContext ctx = *ts->context();
    ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
    dash::xamredir::CallXamExport("XamAvatarShutdown", ctx, ks->memory()->virtual_membase());
    done = true;
    return 0;
  }));
  notify->Create();
  for (int i = 0; i < 100 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));

  if (ngpu::ResetTitle) ngpu::ResetTitle();
  REXLOG_INFO("[titre] mémoire console rendue : {} Mo", ks->ReleaseTitleAllocations() >> 20);
  const auto used = mallinfo2();
  malloc_trim(0);  // rend au système ce que le titre a libéré
  REXLOG_INFO("[titre] allocateur hôte : {} Mo utilisés, {} Mo libres gardés", (used.uordblks + used.hblkhd) >> 20, used.fordblks >> 20);
  auto* runtime = rex::Runtime::instance();
  std::string path;
  {
    auto old = ks->GetExecutableModule();
    path = old->path();
    ks->UnloadUserModule(old, false);
  }
  LogGuestHeaps("image déchargée");
  const auto status = runtime->LoadXexImage("game:\\dash.xex");
  auto main = XSUCCEEDED(status) ? runtime->PrepareModuleLaunch() : nullptr;
  REXLOG_INFO("[titre] {} rechargé : 0x{:08X}, fil principal {}", path, uint32_t(status), main ? "créé" : "REFUSÉ");
  if (main) main->Resume();
  rex::FlushLogging();
}

}  // namespace

bool Enabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_TITLE_SWAP");
    return e && *e && *e != '0';  // DASH_TITLE_SWAP=0 = coupé (il l'activait : variable seulement testée présente)
  }();
  return on;
}

void Reload() {
  auto* ks = REX_KERNEL_STATE();
  ks->set_keep_alive_after_title();
  std::thread(Swap, ks).detach();
  rex::system::XThread::GetCurrentThread()->Exit(0);
  std::abort();  // Exit ne revient pas
}

}  // namespace dash::titleswap
