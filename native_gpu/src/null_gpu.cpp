// native_gpu : « GPU nul ». Le D3D invité écrit ses commandes dans un tampon d'anneau et attend, en scrutant un
// compteur écrit en retour par le GPU (`*(dev+10896)` = adresse de l'identifiant, `dev+10908` = dernière position
// émise), que le GPU ait consommé ses commandes. Ici personne ne lit ces commandes (le rendu natif remplace chaque
// fonction de dessin/état) : « tout est consommé » est publié aux attentes interceptées et au kick ; un fil le republie
// en plus à intervalle fixe pour que le code invité qui lit le compteur ailleurs ne bloque jamais. Les offsets ci-dessous sont ceux de D3D 2.0.5526 lié dans dash.xex 6770.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>
#include <runtime/thread.h>

#include "ngpu.h"
#include NGPU_PROFILE_HEADER

namespace ngpu {
namespace {
// Plusieurs peripheriques D3D (le Dashboard et celui de dashnui.xex) : chacun a son bloc de retour a publier. Le premier recoit le vblank.
constexpr int kMaxDevices = 4;
std::atomic<uint32_t> g_devs[kMaxDevices] = {};
std::atomic<bool> g_started{false};

// Periode de publication, en microsecondes (a 1000, le meme reveil que le tic du noyau). A 100 us elle faisait a elle seule la moitie des reveils du Dashboard au repos.
// DASH_NGPU_FENCE_US change la periode (100 = ancienne valeur, pour comparer).
std::chrono::microseconds FencePeriod() {
  const char* e = std::getenv("DASH_NGPU_FENCE_US");
  const long us = e ? std::atol(e) : 0;
  return std::chrono::microseconds(us > 0 ? us : 1000);
}

void PublishFences() {
  auto* mem = runtime::system::kernel_memory();
  for (auto& slot : g_devs) {
    const uint32_t dev = slot.load();
    if (!dev) continue;
    auto* d = mem->TranslateVirtual<uint8_t*>(dev);
    uint32_t idp = Be32(d + ngpu_profile::kFencePtr);
    if (idp) {
      auto* id = mem->TranslateVirtual<uint8_t*>(idp);
      PutBe32(id, Be32(d + ngpu_profile::kFenceValue));
    }
  }
}
// Vrai si `dev` vient d'etre ajoute.
bool AddDevice(uint32_t dev) {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  for (auto& slot : g_devs) {
    if (slot.load() == dev) return false;
  }
  for (auto& slot : g_devs) {
    if (slot.load() == 0) {
      slot.store(dev);
      return true;
    }
  }
  return false;
}
}  // namespace

// Interruption de retour de balayage (vblank) : le D3D invité compte les images affichées et libère les échanges en
// attente (dev+16532, file des Swap à +16684/+16688) dans son gestionnaire 92121210(dev), appelé en temps normal par le
// GPU à 60 Hz via le rappel enregistré par VdSetGraphicsInterruptCallback. Sans GPU on appelle ce gestionnaire nous-mêmes.
static runtime::system::object_ref<runtime::system::XHostThread> g_vblank[4];  // un fil par peripherique (le Dashboard, puis dashnui)
static int g_vblank_count = 0;
static std::atomic<uint32_t> g_title{0};  // change de titre : les fils de balayage de l'ancien se terminent
static void StartVblank(uint32_t dev) {
  if (g_vblank_count >= 4) return;
  auto& slot = g_vblank[g_vblank_count++];
  slot = runtime::system::object_ref<runtime::system::XHostThread>(
      new runtime::system::XHostThread(runtime::system::kernel_state(), 128 * 1024, 0, [dev, title = g_title.load()]() {
        auto next = std::chrono::steady_clock::now();
        for (;;) {
          next += std::chrono::microseconds(16667);
          std::this_thread::sleep_until(next);
          if (title != g_title.load()) break;
          auto* t = runtime::system::XThread::GetCurrentThread();
          t->SetActiveCpu(2);
          uint64_t args[] = {dev};
          runtime::system::kernel_state()->function_dispatcher()->ExecuteInterrupt(t->thread_state(), ngpu_profile::kVblankHandler, args, 1);
        }
        return 0;
      }));
  slot->set_name("native-vblank");
  slot->Create();
}

// Mémorise le périphérique D3D invité et démarre le fil de complétion (premier appel).
void NullGpuAttach(uint32_t dev) {
  if (!dev) return;
  // D3D n'a pas fini de s'initialiser tant que le pointeur de retour du GPU est nul : ne rien declencher avant.
  if (!Be32(runtime::system::kernel_memory()->TranslateVirtual<uint8_t*>(dev) + ngpu_profile::kFencePtr)) return;
  if (!AddDevice(dev)) return;  // deja connu
  // La publication dure autant que le processus (la file du tic, globale, survit a cette statique).
  static std::unique_ptr<runtime::thread::HighResolutionTimer> fence_timer;
  if (!g_started.exchange(true)) fence_timer = runtime::thread::HighResolutionTimer::CreateRepeating(FencePeriod(), PublishFences);
  if (!std::getenv("DASH_NGPU_NOVBLANK")) StartVblank(dev);
}
// ---- Rappels D3DDevice::InsertCallback (type 0 = immediat, 1 = differe) ----
// Sur la console, InsertCallback ecrit dans le tampon de commandes deux ecritures de registres de travail (fonction, contexte) puis une
// interruption du processeur de commandes : quand le GPU atteint ce point, la routine d'interruption de D3D (VdSetGraphicsInterruptCallback)
// appelle la fonction avec le contexte. Ici personne ne lit le tampon : sans ce relais, un rappel n'est jamais appele (dashnui.xex s'en sert
// pour enchainer sa chaine de suivi : rappel differe 9E6B0F80 qui prend l'image traitee, puis rappel immediat 9E6AC2F8 qui reveille son
// fil de travail). Les Resolve de dashnui sont relus de facon synchrone dans leur crochet : tout travail GPU anterieur est donc termine
// quand le rappel est mis en file. Un seul fil execute les rappels dans l'ordre d'insertion (celui du GPU).
// Le GPU ne lit l'anneau qu'apres le kick (10780, fin de sub_9E6B1260) : un rappel insere reste en attente jusqu'au kick de son
// peripherique (NullGpuKick). Sans cela, le rappel differe 9E6B0F80 passait avant la fin de sub_9E6B1260, dont l'appel de 9E6AC350
// executait alors les tampons de commande de dashnui (11561) sur le fil principal du Dashboard (rappel vblank appele par la
// presentation 9218EAB0) : interface affamee sur lavapipe (OOBE du premier usage figee, mesure le 2026-12-04).
namespace {
struct GpuCallback { uint32_t type, fn, context, dev; };
std::mutex g_cb_mu;
std::condition_variable g_cb_cv;
std::deque<GpuCallback> g_cb_queue;
std::deque<GpuCallback> g_cb_pending;  // inseres, kick de leur peripherique pas encore vu
bool g_cb_started = false;
runtime::system::object_ref<runtime::system::XHostThread> g_cb_thread;
std::atomic<uint64_t> g_cb_run{0};

void CallbackLoop() {
  auto* ks = runtime::system::kernel_state();
  auto* t = runtime::system::XThread::GetCurrentThread();
  t->SetActiveCpu(2);
  for (;;) {
    GpuCallback cb;
    {
      std::unique_lock<std::mutex> lock(g_cb_mu);
      g_cb_cv.wait(lock, [] { return !g_cb_queue.empty(); });
      cb = g_cb_queue.front();
      g_cb_queue.pop_front();
    }
    uint64_t args[] = {cb.context};
    const auto t0 = std::chrono::steady_clock::now();
    if (cb.type == 0)
      ks->function_dispatcher()->ExecuteInterrupt(t->thread_state(), cb.fn, args, 1);
    else
      ks->function_dispatcher()->Execute(t->thread_state(), cb.fn, args, 1);
    static const bool diag = std::getenv("DASH_NGPU_DIAG") != nullptr;
    if (diag) {  // relais des rappels GPU : rappels/s, temps moyen/max, occupation, toutes les 10 s (kinect_skeleton.md CAUSE 11)
      static auto since = t0;
      static double sum = 0, mx = 0;
      static uint32_t n = 0;
      const auto t1 = std::chrono::steady_clock::now();
      const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
      sum += ms;
      mx = std::max(mx, ms);
      ++n;
      const double secs = std::chrono::duration<double>(t1 - since).count();
      if (secs >= 10) {
        std::fprintf(stderr, "[ngpu-diag] rappels GPU : %.1f/s, %.2f ms moyen, %.2f ms max, occupation %.0f %%\n", n / secs, sum / n, mx,
                     100.0 * sum / (secs * 1000));
        since = t1;
        sum = mx = 0;
        n = 0;
      }
    }
    const uint64_t n = ++g_cb_run;
    if (n <= 3 || n % 1000 == 0) NGPU_LOG("rappel GPU #%llu : type %u fonction %08X contexte %08X", (unsigned long long)n, cb.type, cb.fn, cb.context);
  }
}
}  // namespace

// Fin de titre : ses périphériques, ses fils de balayage et ses rappels GPU en attente disparaissent avec lui.
void NullGpuReset() {
  ++g_title;
  for (auto& slot : g_devs) slot.store(0);
  for (int i = 0; i < g_vblank_count; ++i) {
    if (g_vblank[i]) g_vblank[i]->Wait(0, 0, 0, nullptr);
    g_vblank[i] = nullptr;
  }
  g_vblank_count = 0;
  std::lock_guard<std::mutex> lock(g_cb_mu);
  g_cb_queue.clear();
  g_cb_pending.clear();
}

// Met en file le rappel (type, fonction, contexte) inseré par D3DDevice::InsertCallback.
void NullGpuInsertCallback(uint32_t type, uint32_t fn, uint32_t context, uint32_t dev) {
  if (!fn) return;
  {
    std::lock_guard<std::mutex> lock(g_cb_mu);
    g_cb_pending.push_back({type, fn, context, dev});
    if (!g_cb_started) {
      g_cb_started = true;
      g_cb_thread = runtime::system::object_ref<runtime::system::XHostThread>(
          new runtime::system::XHostThread(runtime::system::kernel_state(), 256 * 1024, 0, [] {
            CallbackLoop();
            return 0;
          }));
      g_cb_thread->set_name("native-gpu-callbacks");
      g_cb_thread->Create();
    }
  }
}
// Kick du peripherique `dev` : ses rappels en attente passent dans la file du relais, dans l'ordre d'insertion.
void NullGpuKick(uint32_t dev) {
  bool moved = false;
  {
    std::lock_guard<std::mutex> lock(g_cb_mu);
    for (auto it = g_cb_pending.begin(); it != g_cb_pending.end();) {
      if (it->dev != dev) {
        ++it;
        continue;
      }
      g_cb_queue.push_back(*it);
      it = g_cb_pending.erase(it);
      moved = true;
    }
  }
  if (moved) g_cb_cv.notify_one();
}
// Publie tout de suite la consommation complète (utilisé par les crochets d'attente de fence).
void NullGpuCompleteNow(uint8_t* base, uint32_t dev) {
  NullGpuAttach(dev);
  uint32_t idp = Be32(base + dev + ngpu_profile::kFencePtr);
  if (idp) PutBe32(base + idp, Be32(base + dev + ngpu_profile::kFenceValue));
}
}  // namespace ngpu
