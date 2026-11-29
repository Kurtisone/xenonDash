// native_gpu : « GPU nul ». Le D3D invité écrit ses commandes dans un tampon d'anneau et attend, en scrutant un
// compteur écrit en retour par le GPU (`*(dev+10896)` = adresse de l'identifiant, `dev+10908` = dernière position
// émise), que le GPU ait consommé ses commandes. Ici personne ne lit ces commandes (le rendu natif remplace chaque
// fonction de dessin/état) : un fil publie en permanence « tout est consommé » pour que le code invité ne bloque
// jamais. Les offsets ci-dessous sont ceux de D3D 2.0.5526 lié dans dash.xex 6770.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>

#include "ngpu.h"
#include NGPU_PROFILE_HEADER

namespace ngpu {
namespace {
// Plusieurs peripheriques D3D (le Dashboard et celui de dashnui.xex) : chacun a son bloc de retour a publier. Le premier recoit le vblank.
constexpr int kMaxDevices = 4;
std::atomic<uint32_t> g_devs[kMaxDevices] = {};
std::atomic<bool> g_started{false};

void Loop() {
  auto* mem = rex::system::kernel_memory();
  for (;;) {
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
    std::this_thread::sleep_for(std::chrono::microseconds(100));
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
static rex::system::object_ref<rex::system::XHostThread> g_vblank[4];  // un fil par peripherique (le Dashboard, puis dashnui)
static int g_vblank_count = 0;
static void StartVblank(uint32_t dev) {
  if (g_vblank_count >= 4) return;
  auto& slot = g_vblank[g_vblank_count++];
  slot = rex::system::object_ref<rex::system::XHostThread>(
      new rex::system::XHostThread(rex::system::kernel_state(), 128 * 1024, 0, [dev]() {
        auto next = std::chrono::steady_clock::now();
        for (;;) {
          next += std::chrono::microseconds(16667);
          std::this_thread::sleep_until(next);
          auto* t = rex::system::XThread::GetCurrentThread();
          t->SetActiveCpu(2);
          uint64_t args[] = {dev};
          rex::system::kernel_state()->function_dispatcher()->ExecuteInterrupt(t->thread_state(), ngpu_profile::kVblankHandler, args, 1);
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
  if (!Be32(rex::system::kernel_memory()->TranslateVirtual<uint8_t*>(dev) + ngpu_profile::kFencePtr)) return;
  if (!AddDevice(dev)) return;  // deja connu
  if (!g_started.exchange(true)) std::thread(Loop).detach();
  if (!std::getenv("DASH_NGPU_NOVBLANK")) StartVblank(dev);
}
// ---- Rappels D3DDevice::InsertCallback (type 0 = immediat, 1 = differe) ----
// Sur la console, InsertCallback ecrit dans le tampon de commandes deux ecritures de registres de travail (fonction, contexte) puis une
// interruption du processeur de commandes : quand le GPU atteint ce point, la routine d'interruption de D3D (VdSetGraphicsInterruptCallback)
// appelle la fonction avec le contexte. Ici personne ne lit le tampon : sans ce relais, un rappel n'est jamais appele (dashnui.xex s'en sert
// pour enchainer sa chaine de suivi : rappel differe 9E6B0F80 qui prend l'image traitee, puis rappel immediat 9E6AC2F8 qui reveille son
// fil de travail). Les Resolve de dashnui sont relus de facon synchrone dans leur crochet : tout travail GPU anterieur est donc termine
// quand le rappel est mis en file. Un seul fil execute les rappels dans l'ordre d'insertion (celui du GPU).
namespace {
struct GpuCallback { uint32_t type, fn, context; };
std::mutex g_cb_mu;
std::condition_variable g_cb_cv;
std::deque<GpuCallback> g_cb_queue;
bool g_cb_started = false;
rex::system::object_ref<rex::system::XHostThread> g_cb_thread;
std::atomic<uint64_t> g_cb_run{0};

void CallbackLoop() {
  auto* ks = rex::system::kernel_state();
  auto* t = rex::system::XThread::GetCurrentThread();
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
    if (cb.type == 0)
      ks->function_dispatcher()->ExecuteInterrupt(t->thread_state(), cb.fn, args, 1);
    else
      ks->function_dispatcher()->Execute(t->thread_state(), cb.fn, args, 1);
    const uint64_t n = ++g_cb_run;
    if (n <= 3 || n % 1000 == 0) NGPU_LOG("rappel GPU #%llu : type %u fonction %08X contexte %08X", (unsigned long long)n, cb.type, cb.fn, cb.context);
  }
}
}  // namespace

// Met en file le rappel (type, fonction, contexte) inseré par D3DDevice::InsertCallback.
void NullGpuInsertCallback(uint32_t type, uint32_t fn, uint32_t context) {
  if (!fn) return;
  {
    std::lock_guard<std::mutex> lock(g_cb_mu);
    g_cb_queue.push_back({type, fn, context});
    if (!g_cb_started) {
      g_cb_started = true;
      g_cb_thread = rex::system::object_ref<rex::system::XHostThread>(
          new rex::system::XHostThread(rex::system::kernel_state(), 256 * 1024, 0, [] {
            CallbackLoop();
            return 0;
          }));
      g_cb_thread->set_name("native-gpu-callbacks");
      g_cb_thread->Create();
    }
  }
  g_cb_cv.notify_one();
}
// Publie tout de suite la consommation complète (utilisé par les crochets d'attente de fence).
void NullGpuCompleteNow(uint8_t* base, uint32_t dev) {
  NullGpuAttach(dev);
  uint32_t idp = Be32(base + dev + ngpu_profile::kFencePtr);
  if (idp) PutBe32(base + idp, Be32(base + dev + ngpu_profile::kFenceValue));
}
}  // namespace ngpu
