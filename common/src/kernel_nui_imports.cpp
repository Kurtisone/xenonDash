// xenondash common - imports de dashnui.xex recompilé que le runtime ne sert pas (docs/xam_recompile.md, work/notes/dashnui_recomp.md).
//
// dashnui.xex (runtime NUI de Kinect, chargé par dash.xex) importe 100 fonctions de dash.xex par ordinal (bibliothèque D3D du
// Dashboard) et des fonctions noyau/XAM. Ici :
//   - dash::nui::CallDashExport : exécute la fonction recompilée de dash.xex portant l'ordinal (table d'exports de dash.xex, base
//     10000) ; appelée par les thunks de dashboards/.../generated/imports/dashnui_dash_imports.cpp (produit par tools/gen_nui_dash_imports.py) ;
//   - les imports noyau dont le runtime n'a qu'un stub (qui laisse r3, souvent « succès » à tort, et n'écrit pas ses sorties) :
//     KeSetTimer, EtxProducerLog/Unregister, KeSave/RestoreFloatingPointState, RtlUpcase/DowncaseUnicodeChar, XeKeysGetConsoleID,
//     XAudio*RenderDriver*. Les imports `xam.xex` de dashnui passent par XAM recompilé (tools/gen_module_xam_imports.py).

#include "kernel_runtime_fn.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xex_module.h>
#include <runtime/system/xtimer.h>

namespace dash::nui {

namespace {
constexpr uint16_t kDashOrdBase = 10000;
constexpr int kMaxThunks = 512;
struct Cache {
  std::atomic<uint32_t> thunk{0};
  std::atomic<PPCFunc*> fn{nullptr};
  std::atomic<uint32_t> addr{0};
};
Cache g_cache[kMaxThunks];
std::atomic<int> g_unresolved{0};
}  // namespace

// Exécute la fonction de dash.xex d'ordinal `ordinal` avec le contexte de l'appelant (comme le ferait le thunk du chargeur).
// DASH_NUI_IMPORT_STATS=1 : appels de dashnui vers dash.xex par ordinal, journalises toutes les 5 s (diagnostic : activite GPU par image).
static void CountImport(uint16_t ordinal) {
  static const bool on = [] { const char* e = std::getenv("DASH_NUI_IMPORT_STATS"); return e && e[0] == '1'; }();
  if (!on) return;
  static std::atomic<uint64_t> counts[2048];
  static std::atomic<int64_t> next_log{0};
  if (ordinal >= kDashOrdBase && ordinal < kDashOrdBase + 2048) counts[ordinal - kDashOrdBase]++;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t due = next_log.load();
  if (now < due || !next_log.compare_exchange_strong(due, now + 5000)) return;
  if (due == 0) return;  // premier passage : amorce
  std::string line;
  for (int i = 0; i < 2048; ++i)
    if (const uint64_t n = counts[i].load()) line += " #" + std::to_string(kDashOrdBase + i) + "=" + std::to_string(n);
  RTLOG_INFO("[nui-imports]{}", line);
}

void CallDashExport(uint16_t ordinal, uint32_t thunk, PPCContext& ctx, uint8_t* base) {
  CountImport(ordinal);
  Cache* c = nullptr;
  for (int i = 0; i < kMaxThunks; ++i) {
    uint32_t t = g_cache[i].thunk.load();
    if (t == thunk) { c = &g_cache[i]; break; }
    if (t == 0) {
      uint32_t expected = 0;
      if (g_cache[i].thunk.compare_exchange_strong(expected, thunk) || expected == thunk) { c = &g_cache[i]; break; }
    }
  }
  if (!c) { ctx.r3.u64 = 0; return; }
  PPCFunc* fn = c->fn.load();
  if (!fn) {
    auto* ks = RT_KERNEL_STATE();
    auto exe = ks ? ks->GetExecutableModule() : nullptr;
    uint32_t addr = 0;
    if (exe && exe->xex_module()) addr = exe->xex_module()->GetProcAddress(ordinal);
    fn = addr ? ks->function_dispatcher()->GetFunction(addr) : nullptr;
    if (!fn) {
      if (g_unresolved.fetch_add(1) < 40)
        RTLOG_WARN("[nui] import dash.xex #{} (thunk 0x{:08X}, lr=0x{:08X}) : fonction 0x{:08X} absente de dash.xex recompilé", ordinal, thunk,
                    static_cast<uint32_t>(ctx.lr), addr);
      ctx.r3.u64 = 0;
      return;
    }
    c->addr.store(addr);
    c->fn.store(fn);
    RTLOG_INFO("[nui] import dash.xex #{} -> 0x{:08X} (premier appel, lr=0x{:08X})", ordinal - 0, addr, static_cast<uint32_t>(ctx.lr));
    static const bool ret_log = [] { const char* e = std::getenv("DASH_NUI_IMPORT_STATS"); return e && e[0] == '1'; }();
    if (ret_log) {  // diagnostic : valeur de retour du premier appel (échec d'un import du Dashboard par un module NUI)
      const uint32_t lr = static_cast<uint32_t>(ctx.lr);
      fn(ctx, base);
      RTLOG_INFO("[nui] import dash.xex #{} : premier retour r3=0x{:08X} (lr=0x{:08X})", ordinal, ctx.r3.u32, lr);
      return;
    }
  }
  fn(ctx, base);
}

// Exécute la fonction d'ordinal `ordinal` du module recompilé `module` (chemin invité ou nom reconnu par KernelState::GetModule), avec le
// contexte de l'appelant : imports de dashnui.xex par dash.nuihub.xex (generated/imports/dash_nuihub_dash_imports.cpp). Même cache de thunks que
// CallDashExport (les adresses de thunk de modules distincts ne se recouvrent pas). Module absent (non chargé) : r3 = 0, avertissement.
void CallModuleExport(const char* module, uint16_t ordinal, uint32_t thunk, PPCContext& ctx, uint8_t* base) {
  Cache* c = nullptr;
  for (int i = 0; i < kMaxThunks; ++i) {
    uint32_t t = g_cache[i].thunk.load();
    if (t == thunk) { c = &g_cache[i]; break; }
    if (t == 0) {
      uint32_t expected = 0;
      if (g_cache[i].thunk.compare_exchange_strong(expected, thunk) || expected == thunk) { c = &g_cache[i]; break; }
    }
  }
  if (!c) { ctx.r3.u64 = 0; return; }
  PPCFunc* fn = c->fn.load();
  if (!fn) {
    auto* ks = RT_KERNEL_STATE();
    uint32_t addr = 0;
    runtime::system::object_ref<runtime::system::XModule> mod = ks ? ks->GetModule(module) : nullptr;
    if (!mod) {
      // Nom nu (« dashnui.xex ») : le module est enregistré sous son chemin de la partition système étendue.
      mod = ks ? ks->GetModule(std::string("\\Device\\Harddisk0\\SystemExtPartition\\20352400\\") + module) : nullptr;
    }
    auto* um = mod ? dynamic_cast<runtime::system::UserModule*>(mod.get()) : nullptr;
    if (um && um->xex_module()) addr = um->xex_module()->GetProcAddress(ordinal);
    fn = addr ? ks->function_dispatcher()->GetFunction(addr) : nullptr;
    if (!fn) {
      if (g_unresolved.fetch_add(1) < 40)
        RTLOG_WARN("[nui] import {} #{} (thunk 0x{:08X}, lr=0x{:08X}) : fonction 0x{:08X} absente (module {})", module, ordinal, thunk,
                    static_cast<uint32_t>(ctx.lr), addr, mod ? "chargé" : "non chargé");
      ctx.r3.u64 = 0;
      return;
    }
    c->addr.store(addr);
    c->fn.store(fn);
    RTLOG_INFO("[nui] import {} #{} -> 0x{:08X} (premier appel, lr=0x{:08X})", module, ordinal, addr, static_cast<uint32_t>(ctx.lr));
  }
  fn(ctx, base);
}

}  // namespace dash::nui

// ---- noyau ------------------------------------------------------------------------------------------------------------------

// XexGetModuleHandle((char*)-1, &handle) : module appelant (le CRT de dash.nuihub.xex l'emploie pour construire le locator de ressource
// « section://<module>,nuihub#... » de son habillage). Le runtime lit -1 comme un pointeur de chaîne (introuvable : *handle = 0), puis le
// XuiLoadSkin du Dashboard rend E_FAIL (mesuré le 2026-11-29 : import dash.xex #10226 -> 0x80004005, Kinect Hub sans scène).
// Ici : le module recompilé de la partition système étendue dont l'image contient l'appelant (ctx.lr) ; sinon le runtime.
RT_HOOK_RAW(__imp__XexGetModuleHandle) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__XexGetModuleHandle");
  if (ctx.r3.u32 == 0xFFFFFFFFu && ctx.r4.u32) {
    auto* ks = RT_KERNEL_STATE();
    const uint32_t lr = static_cast<uint32_t>(ctx.lr);
    // Tout module chargé à la demande par le Dashboard (g_cache_modules, dash_xam_runtime.cpp) et nuihud. Sans dash.firstuse.xex,
    // sa scène « section://<module>,dashfirs#Welcome.xur » visait un module invalide : E_FAIL, boîte Xbox LIVE 80004005.
    static const char* const kCandidates[] = {"dash.nuihub.xex",       "dashnui.xex",        "nuihud.xex",
                                              "dash.firstuse.xex",     "dash.NuiFirstUse.xex", "dash.natalpregame.xex",
                                              "Dash.NuiTroubleshooter.lex"};
    for (const char* n : kCandidates) {
      auto mod = ks ? ks->GetModule(std::string("\\Device\\Harddisk0\\SystemExtPartition\\20352400\\") + n) : nullptr;
      auto* um = mod ? dynamic_cast<runtime::system::UserModule*>(mod.get()) : nullptr;
      if (!um || !um->xex_module()) continue;
      const uint32_t b = um->xex_module()->base_address();
      if (lr < b || lr >= b + um->xex_module()->image_size()) continue;
      const uint32_t h = __builtin_bswap32(um->hmodule_ptr());
      std::memcpy(base + ctx.r4.u32, &h, 4);
      static std::atomic<int> logged{0};
      if (logged.fetch_add(1) < 4)
        RTLOG_INFO("[nui] XexGetModuleHandle(-1) par {} (lr=0x{:08X}) -> module 0x{:08X}", n, lr, um->hmodule_ptr());
      ctx.r3.u64 = 0;
      return;
    }
  }
  rt(ctx, base);
}


// KeSetTimer(timer, dueTime, dpc) : comme KeSetTimerEx (kernel_timers.cpp) sans période. Renvoie TRUE si la minuterie était armée.
namespace dash::timers {
uint32_t SetTimer(uint8_t* base, uint32_t ktimer, int64_t due_time, uint32_t period_ms, uint32_t dpc);
}
RT_HOOK_RAW(__imp__KeSetTimer) {
  ctx.r3.u64 = dash::timers::SetTimer(base, ctx.r3.u32, static_cast<int64_t>(ctx.r4.s64), 0, ctx.r5.u32);
}

// Traces de télémétrie (ETW de la console) : sans destinataire.
RT_HOOK_RAW(__imp__EtxProducerLog) { (void)base; ctx.r3.u64 = 0; }
RT_HOOK_RAW(__imp__EtxProducerUnregister) { (void)base; ctx.r3.u64 = 0; }

// KeSaveFloatingPointState / KeRestoreFloatingPointState : sans objet sur l'hôte (état flottant par fil), succès.
RT_HOOK_RAW(__imp__KeSaveFloatingPointState) { (void)base; ctx.r3.u64 = 0; }
RT_HOOK_RAW(__imp__KeRestoreFloatingPointState) { (void)base; ctx.r3.u64 = 0; }

namespace {
// Majuscule/minuscule d'un caractère UTF-16 : ASCII, Latin-1, grec et cyrillique de base (assez pour les noms de fichiers et de profils).
uint16_t Upcase(uint16_t c) {
  if (c >= 'a' && c <= 'z') return c - 0x20;
  if (c < 0x80) return c;
  if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 0x20;
  if (c == 0xFF) return 0x178;
  if (c == 0xB5) return 0x39C;
  if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 0x20;
  if (c >= 0x430 && c <= 0x44F) return c - 0x20;
  if (c >= 0x450 && c <= 0x45F) return c - 0x50;
  if (c >= 0x100 && c <= 0x17F && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F) {
    const bool odd_lower = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
    if (odd_lower ? (c & 1) == 0 : (c & 1) == 1) return c - 1;
  }
  return c;
}
uint16_t Downcase(uint16_t c) {
  if (c >= 'A' && c <= 'Z') return c + 0x20;
  if (c < 0x80) return c;
  if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 0x20;
  if (c == 0x178) return 0xFF;
  if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2) return c + 0x20;
  if (c >= 0x410 && c <= 0x42F) return c + 0x20;
  if (c >= 0x400 && c <= 0x40F) return c + 0x50;
  if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x138 && c != 0x149 && c != 0x17F) {
    const bool odd_lower = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
    if (odd_lower ? (c & 1) == 1 : (c & 1) == 0) return c + 1;
  }
  return c;
}
}  // namespace

RT_HOOK_RAW(__imp__RtlUpcaseUnicodeChar) { (void)base; ctx.r3.u64 = Upcase(static_cast<uint16_t>(ctx.r3.u32)); }
RT_HOOK_RAW(__imp__RtlDowncaseUnicodeChar) { (void)base; ctx.r3.u64 = Downcase(static_cast<uint16_t>(ctx.r3.u32)); }

// XeKeysGetConsoleID(PBYTE consoleId, PCHAR hexString) : identifiant de console (5 octets) et sa forme hexadécimale (12 caractères + 0).
// Pas d'identifiant de console : zéros (valeur neutre, rien de fabriqué) ; seules les sorties demandées sont écrites.
// Exception, tâche des ressources d'avatar de XAM 13604 (sub_81B15D78, message 0x600006 de l'application F2, appel de retour
// 0x81B15DB0, manifeste en r29) : un manifeste dont l'identifiant de console (+904, 5 octets) égale celui de la console est
// « local » et doit porter un XUID (+896) ; XUID nul -> 0x8000FFFF (XamAvatarGetAssets en échec). Les avatars aléatoires
// (XamAvatarGetMetadataRandom : avatars de l'OOBE Kinect, docs/kinect_ui.md « OOBE ») ont identifiant et XUID nuls : identiques aux
// zéros d'ici, jamais à l'identifiant (non nul) d'une vraie console. Pour un tel manifeste (XUID nul), l'identifiant rendu diffère
// de celui du manifeste (octets inversés) : chemin « autre console », comme sur console. Manifeste à XUID non nul : zéros.
namespace {
bool AvatarAssetsForeignConsoleId(PPCContext& ctx, uint8_t* base, uint8_t id[5]) {
  constexpr uint32_t kRet = 0x81B15DB0u;      // retour du bl XeKeysGetConsoleID de sub_81B15D78
  constexpr uint32_t kMrR29R3 = 0x7C7D1B78u;  // 0x81B15D88 : mr r29,r3 (manifeste), garde de version de XAM
  if (static_cast<uint32_t>(ctx.lr) != kRet) return false;
  uint32_t insn;
  std::memcpy(&insn, base + 0x81B15D88u, 4);
  const uint32_t m = ctx.r29.u32;
  if (__builtin_bswap32(insn) != kMrR29R3 || m == 0) return false;
  uint64_t xuid;
  std::memcpy(&xuid, base + m + 896, 8);
  if (xuid != 0) return false;
  for (int i = 0; i < 5; ++i) id[i] = static_cast<uint8_t>(base[m + 904 + i] ^ 0xFF);
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 4)
    RTLOG_INFO("[avatar] XeKeysGetConsoleID (ressources d'avatar, manifeste {:08X} sans XUID) : identifiant différent du manifeste",
                m);
  return true;
}
}  // namespace
RT_HOOK_RAW(__imp__XeKeysGetConsoleID) {
  uint8_t id[5] = {};
  AvatarAssetsForeignConsoleId(ctx, base, id);
  if (ctx.r3.u32) std::memcpy(base + ctx.r3.u32, id, 5);
  if (ctx.r4.u32) {  // forme texte : inchangée (aucun appelant mesuré ne la demande avec l'exception ci-dessus)
    std::memset(base + ctx.r4.u32, '0', 12);
    base[ctx.r4.u32 + 12] = 0;
  }
  ctx.r3.u64 = 0;
}

// Annulation d'écho multicanal du pilote audio (clients MEC) : aucun pilote ici. Le client est « enregistré » (poignée écrite par r4),
// la capture ne rend aucune trame (le tampon de l'appelant est laissé tel quel), le compteur d'horloge avance de 1 par 256 échantillons
// de 48 kHz (5,33 ms).
namespace dash::kinect_hle {
uint32_t RegisterMecClient(uint32_t cb, uint32_t ctx);  // kernel_kinect.cpp : rappel appelé à chaque trame de rendu
void UnregisterMecClient(uint32_t h);
}
RT_HOOK_RAW(__imp__XAudioRegisterRenderDriverMECClient) {
  auto r32 = [base](uint32_t a) {
    uint32_t v;
    std::memcpy(&v, base + a, 4);
    return __builtin_bswap32(v);
  };
  const uint32_t h = ctx.r3.u32 ? dash::kinect_hle::RegisterMecClient(r32(ctx.r3.u32), r32(ctx.r3.u32 + 4)) : 1;
  if (ctx.r4.u32) {
    uint32_t v = __builtin_bswap32(h ? h : 1);
    std::memcpy(base + ctx.r4.u32, &v, 4);
  }
  ctx.r3.u64 = 0;
}
RT_HOOK_RAW(__imp__XAudioUnregisterRenderDriverMECClient) {
  (void)base;
  dash::kinect_hle::UnregisterMecClient(ctx.r3.u32);
  ctx.r3.u64 = 0;
}
RT_HOOK_RAW(__imp__XAudioCaptureRenderDriverFrame) { (void)base; ctx.r3.u64 = 0; }
namespace dash::kinect_hle {
uint32_t RenderDriverTic();  // kernel_kinect.cpp : même origine que l'horodatage des trames de micro (Mca 30)
}
RT_HOOK_RAW(__imp__XAudioGetRenderDriverTic) {
  (void)base;
  ctx.r3.u64 = dash::kinect_hle::RenderDriverTic();  // 1 par 5,333 ms
}
