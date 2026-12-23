// xenondash common - appels vidéo du noyau pour XAM recompilé et le HUD (palier G).
//
// VdQuerySystemCommandBuffer : le runtime le laisse en stub (r3 inchangé, soit 0). XAM l'appelle dans des boucles d'attente
// (sub_8189DFF0 : « répéter tant que le résultat est nul », fil du HUD) : avec un résultat nul, le fil tourne sans fin à
// 100 % d'un cœur (4,5 millions d'appels en 20 s). Ici : 1 (tampon de commandes système disponible) pour les appels venant
// de XAM ; les autres appelants gardent le stub du runtime. Le HUD n'écrit pas dans ce tampon par cet appel.

#include <cstring>
#include <iterator>

#include <runtime/hook.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>

#include "dash_xam_runtime.h"
#include "kernel_runtime_fn.h"

RT_HOOK_RAW(__imp__VdQuerySystemCommandBuffer) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdQuerySystemCommandBuffer");
  if (dash::xamrt::InXamImage(static_cast<uint32_t>(ctx.lr))) ctx.r3.u64 = 1;
  else rt(ctx, base);
}

// VdSetSystemCommandBuffer(descripteur) : le runtime l'ignore (stub). XAM l'appelle à chaque image du HUD (rendu XUI de XAM
// recompilé : commandes GPU dans un tampon système). DASH_TRACE_VD=<n> : journalise les n premiers descripteurs (14 mots)
// et les premiers mots du tampon désigné (diagnostic, palier G).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include <runtime/logging.h>
#include <runtime/system/kernel_state.h>

#include "kernel_video.h"

// Plan overlay du contrôleur d'affichage (registres AVIVO D1OVL, index 0x1860-0x186B). XAM n'affiche pas ses notifications par
// le HUD plein écran : il résout le toast dans une petite surface et programme le plan overlay par des écritures de registres
// (paquets PM4 de type 0, entre D1OVL_UPDATE = verrou et 0) à la fin du tampon de commandes système. Mesure du 2026-11-25 (toast
// « a signed out ») : surface 0x1F463000, pas de 256, Resolve 244x90, fenêtre START (512,576) - END (756,666) sur le bureau
// 1280x720, soit en bas au centre ; ENABLE = 0 six secondes plus tard. Sans ce suivi, le compositeur étirait la surface 244x90 en
// plein écran (toast géant flou au milieu de l'écran).
namespace dash::vd {
namespace {
constexpr uint32_t kOvlFirst = 0x1860, kOvlLast = 0x186B;  // D1OVL_ENABLE .. D1OVL_UPDATE
std::mutex g_ovl_mutex;
uint32_t g_ovl_regs[kOvlLast - kOvlFirst + 1] = {};
int32_t g_desktop_w = 1280, g_desktop_h = 720;  // sous g_ovl_mutex : SetDesktopSize

DisplayOverlay Decode(const uint32_t* r) {
  DisplayOverlay o;
  o.enabled = r[0x1860 - kOvlFirst] & 1;
  o.surface = r[0x1864 - kOvlFirst];
  o.pitch = r[0x1866 - kOvlFirst] & 0x3FFF;
  const uint32_t start = r[0x1869 - kOvlFirst], end = r[0x186A - kOvlFirst];
  o.x0 = int32_t((start >> 16) & 0x1FFF);
  o.y0 = int32_t(start & 0x1FFF);
  o.x1 = int32_t((end >> 16) & 0x1FFF);
  o.y1 = int32_t(end & 0x1FFF);
  o.desktop_w = g_desktop_w;
  o.desktop_h = g_desktop_h;
  return o;
}

// Parcourt les paquets PM4 du tampon (mots big-endian, adresse physique) et retient les écritures des registres D1OVL.
void TrackDisplayOverlay(const uint8_t* phys, uint32_t address, uint32_t words) {
  auto rd = [&](uint32_t i) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(phys + address + i * 4)); };
  uint32_t regs[kOvlLast - kOvlFirst + 1];
  bool touched = false;
  {
    std::lock_guard<std::mutex> lock(g_ovl_mutex);
    std::copy(std::begin(g_ovl_regs), std::end(g_ovl_regs), regs);
  }
  for (uint32_t i = 0; i < words;) {
    const uint32_t h = rd(i);
    const uint32_t type = h >> 30;
    if (type == 0) {  // écriture de registres : base (bits 0-14), même registre (bit 15), nombre - 1 (bits 16-29)
      const uint32_t count = ((h >> 16) & 0x3FFF) + 1, reg = h & 0x7FFF;
      const bool one = (h >> 15) & 1;
      if (i + 1 + count > words) break;
      const uint32_t last = one ? reg : reg + count - 1;
      if (last >= kOvlFirst && reg <= kOvlLast) {
        for (uint32_t k = 0; k < count; ++k) {
          const uint32_t r = one ? reg : reg + k;
          if (r >= kOvlFirst && r <= kOvlLast) {
            regs[r - kOvlFirst] = rd(i + 1 + k);
            touched = true;
          }
        }
      }
      i += 1 + count;
    } else if (type == 1) {  // deux registres bas (index sur 11 bits) : jamais D1OVL
      i += 3;
    } else if (type == 2) {  // bourrage
      i += 1;
    } else {
      i += 2 + ((h >> 16) & 0x3FFF);
    }
  }
  if (!touched) return;
  DisplayOverlay before, after;
  {
    std::lock_guard<std::mutex> lock(g_ovl_mutex);
    before = Decode(g_ovl_regs);
    std::copy(std::begin(regs), std::end(regs), g_ovl_regs);
    after = Decode(g_ovl_regs);
  }
  if (before.enabled != after.enabled || (after.enabled && (before.surface != after.surface || before.x0 != after.x0 ||
                                                            before.y0 != after.y0 || before.x1 != after.x1 || before.y1 != after.y1)))
    RTLOG_INFO("[vd] plan overlay D1OVL {} : surface {:08X}, pas {}, fenêtre ({},{}) - ({},{})", after.enabled ? "activé" : "désactivé",
                after.surface, after.pitch, after.x0, after.y0, after.x1, after.y1);
}

// Taille de l'affichage remise à XAM (X_DISPLAY_INFO, +0x48/+0x4A, grand-boutistes).
void SetDesktopSize(const uint8_t* display_info) {
  const int32_t w = (display_info[0x48] << 8) | display_info[0x49], h = (display_info[0x4A] << 8) | display_info[0x4B];
  if (w <= 0 || h <= 0) return;
  std::lock_guard<std::mutex> lock(g_ovl_mutex);
  g_desktop_w = w;
  g_desktop_h = h;
}
}  // namespace

DisplayOverlay GetDisplayOverlay() {
  std::lock_guard<std::mutex> lock(g_ovl_mutex);
  return Decode(g_ovl_regs);
}
}  // namespace dash::vd

RT_HOOK_RAW(__imp__VdSetSystemCommandBuffer) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdSetSystemCommandBuffer");
  static const long max_trace = [] {
    const char* e = std::getenv("DASH_TRACE_VD");
    return e && *e ? std::atol(e) : 0L;
  }();
  static std::atomic<long> n{0};
  static std::atomic<uint64_t> total{0};
  total.fetch_add(1);
  if (ctx.r3.u32) {  // descripteur : mot 0 = adresse physique du tampon, mot 1 = taille en mots
    auto rdv = [&](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + a)); };
    const uint32_t p = rdv(ctx.r3.u32), words = rdv(ctx.r3.u32 + 4);
    if (p >= 0x10000 && p < 0x20000000u && words > 0 && words < 0x100000 && p + uint64_t(words) * 4 <= 0x20000000u)
      dash::vd::TrackDisplayOverlay(runtime::system::kernel_memory()->TranslatePhysical(0), p, words);
  }
  if (max_trace > 0 && n.fetch_add(1) < max_trace && ctx.r3.u32) {
    auto rd = [&](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + a)); };
    std::string d;
    char b[16];
    for (uint32_t i = 0; i < 14; ++i) {
      std::snprintf(b, sizeof b, " %08X", rd(ctx.r3.u32 + i * 4));
      d += b;
    }
    RTLOG_INFO("[vd] VdSetSystemCommandBuffer({:08X}) lr={:08X} total={} :{}", ctx.r3.u32,
                static_cast<uint32_t>(ctx.lr), total.load(), d);
    const uint32_t p = rd(ctx.r3.u32);
    if (p >= 0x10000 && p < 0x20000000u) {  // adresse physique
      const uint8_t* phys = runtime::system::kernel_memory()->TranslatePhysical(0);
      std::string e;
      for (uint32_t i = 0; i < 16; ++i) {
        std::snprintf(b, sizeof b, " %08X", __builtin_bswap32(*reinterpret_cast<const uint32_t*>(phys + p + i * 4)));
        e += b;
      }
      RTLOG_INFO("[vd]   tampon {:08X} :{}", p, e);
    }
  }
  // DASH_TRACE_VD_SCAN=<n> (palier N2) : compte les mots non nuls du tampon (taille = mot 1 du descripteur, en mots) à chaque
  // soumission et journalise (au plus n lignes) quand ce compte change : analyse de la structure des tampons du HUD.
  static const long max_scan = [] {
    const char* e = std::getenv("DASH_TRACE_VD_SCAN");
    return e && *e ? std::atol(e) : 0L;
  }();
  if (max_scan > 0 && ctx.r3.u32) {
    static std::atomic<long> nscan{0};
    static std::atomic<uint32_t> last_nz{0xFFFFFFFFu};
    auto rd = [&](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + a)); };
    const uint32_t p = rd(ctx.r3.u32), words = rd(ctx.r3.u32 + 4);
    // Le descripteur donne une adresse PHYSIQUE : ne pas la lire par la vue virtuelle (autre mémoire).
    const uint8_t* phys = runtime::system::kernel_memory()->TranslatePhysical(0);
    auto rdp = [&](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(phys + a)); };
    if (p >= 0x10000 && p < 0x20000000u && words > 0 && words < 0x100000) {
      uint32_t nz = 0, first = 0xFFFFFFFFu, lastnz = 0;
      for (uint32_t i = 0; i < words; ++i)
        if (rdp(p + i * 4)) { ++nz; if (first == 0xFFFFFFFFu) first = i; lastnz = i; }
      if (nz != last_nz.exchange(nz) && nscan.fetch_add(1) < max_scan) {
        std::string e;
        char b[16];
        for (uint32_t i = 0; i < 24 && first != 0xFFFFFFFFu && first + i < words; ++i) {
          std::snprintf(b, sizeof b, " %08X", rdp(p + (first + i) * 4));
          e += b;
        }
        if (const char* dir = std::getenv("DASH_TRACE_VD_DUMP")) {  // fichiers pour l'analyse hors ligne (structure des paquets)
          char fn[512];
          std::snprintf(fn, sizeof fn, "%s/vd_%03ld_%u.bin", dir, (long)nscan.load(), words);
          if (FILE* f = std::fopen(fn, "wb")) {
            std::fwrite(phys + p, 4, words, f);
            std::fclose(f);
          }
        }
        RTLOG_INFO("[vdscan] tampon {:08X} mots={} non-nuls={} premier={} dernier={} :{}", p, words, nz,
                    first == 0xFFFFFFFFu ? -1 : (int)first, (int)lastnz, e);
      }
    }
  }
  // Ne PAS appeler le stub du runtime : il journalise « __imp__VdSetSystemCommandBuffer STUB » à chaque
  // invocation, et XAM l'appelle plusieurs fois par image du HUD. Mesure du 2026-11-20 : 371 443
  // lignes en 40 s, soit ~80 % du journal et l'essentiel du temps perdu ; l'utilisateur a
  // interrompu un chargement qui n'avançait plus. Le runtime n'implémente rien (stub), donc absorber
  // l'appel ne change pas le comportement — seulement le bruit et le coût.
  // DASH_TRACE_VD=1 rétablit la trace détaillée si on en a besoin.
  (void)rt;
  ctx.r3.u64 = 0;  // succès
}

// ---- notifications graphiques vers XAM (palier N2) ----
// Sur la console le noyau appelle les rappels enregistres par VdRegisterXamGraphicsNotification (celui de XAM : sub_818A04F8, r3 = 0, r4 = message
// 1 a 9, r5 = donnees) : message 1 = VdCallGraphicsNotificationRoutines(1, BufferScaling...) du D3D du titre (tailles du tampon d'image et
// de la surface de dessin, 64 octets : u16 fb_largeur, fb_hauteur, bb_largeur, bb_hauteur puis rectangles), message 2 = X_DISPLAY_INFO (88
// octets, tailles de l'affichage aux decalages 0x48/0x4A). Le runtime n'en fait rien (stubs) : XAM gardait des zeros et ses calculs de mise en page
// divisaient par zero (le premier dessin de chaque image du HUD avait des sommets NaN). DASH_XAM_GFXNOTIFY=0 : n'envoie rien.
#include <array>
#include <chrono>
#include <mutex>
#include <thread>

#include <runtime/runtime.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/xthread.h>

namespace {
std::mutex g_gfx_mutex;
uint32_t g_gfx_cb = 0;                        // rappel de XAM
bool g_gfx_have_scaling = false;              // dernier message 1 recu du D3D du titre
std::array<uint8_t, 64> g_gfx_scaling{};      // ... ses 64 octets (grand-boutistes)

bool GfxNotifyEnabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_XAM_GFXNOTIFY");
    return !(e && *e == '0');
  }();
  return on;
}

// Appelle le rappel de XAM (message, donnees copiees dans le tas systeme invite) depuis le fil invite courant.
void CallXamGfxCallback(uint32_t cb, uint32_t message, const uint8_t* data, size_t size, const PPCContext& caller, uint8_t* base) {
  auto* ks = runtime::system::kernel_state();
  PPCFunc* fn = ks->function_dispatcher()->GetFunction(cb);
  if (!fn) {
    RTLOG_WARN("[vd] rappel de XAM 0x{:08X} : fonction absente", cb);
    return;
  }
  const uint32_t guest = ks->memory()->SystemHeapAlloc(0x58);
  std::memset(base + guest, 0, 0x58);
  std::memcpy(base + guest, data, size);
  PPCContext n = caller;
  n.r1.u64 = static_cast<uint32_t>(n.r1.u64) - 0x100;
  n.r3.u64 = 0;
  n.r4.u64 = message;
  n.r5.u64 = guest;
  fn(n, base);
  RTLOG_INFO("[vd] notification graphique {} remise a XAM (rappel 0x{:08X})", message, cb);
}
}  // namespace

// VdRegisterXamGraphicsNotification(rappel, contexte) : le runtime l'ignore (stub) ; ici le rappel est memorise et recoit aussitot (fil dedie,
// apres un court delai : XAM acheve son initialisation) le message 2 puis le dernier message 1 deja emis par le D3D du titre.
RT_HOOK_RAW(__imp__VdRegisterXamGraphicsNotification) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdRegisterXamGraphicsNotification");
  static PPCFunc* info_fn = dash::RuntimeFunction("__imp__VdGetCurrentDisplayInformation");
  const uint32_t cb = ctx.r3.u32;
  if (rt) rt(ctx, base);  // NOEFFECT : r3 = 0 (le retour est ignoré par XAM)
  RTLOG_INFO("[vd] VdRegisterXamGraphicsNotification(0x{:08X}, 0x{:08X}) lr={:08X}", cb, ctx.r4.u32, static_cast<uint32_t>(ctx.lr));
  if (!cb || !info_fn || !GfxNotifyEnabled()) return;
  {
    std::lock_guard<std::mutex> lock(g_gfx_mutex);
    g_gfx_cb = cb;
  }
  auto* ks = runtime::system::kernel_state();
  std::thread([ks, cb] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    static runtime::system::object_ref<runtime::system::XHostThread> host;  // vit jusqu'a la fin du processus
    host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks, cb] {
      auto* ts = runtime::exec::ThreadState::Get();
      if (!ts) return 0;
      uint8_t* mem = ks->memory()->virtual_membase();
      PPCFunc* info = dash::RuntimeFunction("__imp__VdGetCurrentDisplayInformation");
      if (!info) return 0;
      const uint32_t data = ks->memory()->SystemHeapAlloc(0x58);
      std::memset(mem + data, 0, 0x58);
      PPCContext c = *ts->context();
      c.r1.u64 = static_cast<uint32_t>(c.r1.u64) - 0x100;
      c.r3.u64 = data;
      info(c, mem);  // X_DISPLAY_INFO de l'affichage courant
      dash::vd::SetDesktopSize(mem + data);
      CallXamGfxCallback(cb, 2, mem + data, 0x58, *ts->context(), mem);
      std::array<uint8_t, 64> scaling{};
      bool have;
      {
        std::lock_guard<std::mutex> lock(g_gfx_mutex);
        have = g_gfx_have_scaling;
        scaling = g_gfx_scaling;
      }
      if (have) CallXamGfxCallback(cb, 1, scaling.data(), scaling.size(), *ts->context(), mem);
      return 0;
    }));
    host->set_name("XAM gfx notify");
    host->Create();
  }).detach();
}

// VdCallGraphicsNotificationRoutines(message, donnees) : appele par le D3D du titre (dash.xex, XDK 20158 : message 1, BufferScaling) ; le
// noyau le transmet aux rappels enregistres (ici celui de XAM). Memorise pour un rappel enregistre plus tard.
RT_HOOK_RAW(__imp__VdCallGraphicsNotificationRoutines) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdCallGraphicsNotificationRoutines");
  const uint32_t message = ctx.r3.u32, data = ctx.r4.u32;
  if (GfxNotifyEnabled() && message == 1 && data) {
    std::array<uint8_t, 64> copy;
    std::memcpy(copy.data(), base + data, copy.size());
    uint32_t cb;
    {
      std::lock_guard<std::mutex> lock(g_gfx_mutex);
      g_gfx_have_scaling = true;
      g_gfx_scaling = copy;
      cb = g_gfx_cb;
    }
    RTLOG_INFO("[vd] VdCallGraphicsNotificationRoutines(1, {:08X}) lr={:08X} : tampon {}x{}, surface {}x{}", data, static_cast<uint32_t>(ctx.lr),
                (copy[0] << 8) | copy[1], (copy[2] << 8) | copy[3], (copy[4] << 8) | copy[5], (copy[6] << 8) | copy[7]);
    if (cb) CallXamGfxCallback(cb, 1, copy.data(), copy.size(), ctx, base);
  }
  if (rt) rt(ctx, base);
}
