// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - « GPU nul » generique (games/_generic). Voir native_gpu/src/null_gpu.cpp (Dashboard 6770) et la version de Skate
// (git 284759cb:games/45410813/native/null_gpu.cpp) : les adresses et decalages viennent du profil genere par d3d_match.py.
//
// Le D3D invite ecrit ses commandes dans un tampon d'anneau et attend, en scrutant un compteur ecrit en retour par le GPU
// (`*(dev+fence_ptr)` = adresse du bloc de retour, `dev+fence_value` = derniere position emise), que le GPU ait consomme ses
// commandes. Ici personne ne lit ces commandes (le rendu natif remplace chaque fonction de dessin/etat) : un fil publie en
// permanence « tout est consomme » pour que le code invite ne bloque jamais, et un fil de vblank declenche le gestionnaire
// d'interruption graphique 60 fois par seconde (il libere les Swap en attente).

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <chrono>
#include <cstdlib>
#include <thread>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>
#include <runtime/thread.h>

#include "d3d_profile.generated.h"
#include "xd_project.h"
#include "ngpu.h"
#include "pm4_reader.h"
#include "xd_front.h"

namespace ngpu {
namespace {
// Tous les peripheriques vus (un jeu peut en avoir plusieurs : Kinect Adventures! en ouvre un second pour la NUI) : chacun a son
// propre bloc de retour, que le fil publie.
constexpr int kMaxDevices = 8;
std::atomic<uint32_t> g_devs[kMaxDevices] = {};
std::atomic<bool> g_started{false};

// Periode de publication, en microsecondes : a 1000, le meme reveil que le tic du noyau (a 100 us : plus de 6000 reveils par seconde).
// XD_NGPU_FENCE_US change la periode (100 = ancienne valeur, pour comparer).
std::chrono::microseconds FencePeriod() {
  const char* e = std::getenv("XD_NGPU_FENCE_US");
  const long us = e && e[0] ? std::strtol(e, nullptr, 10) : 0;
  return std::chrono::microseconds(us > 0 ? us : 1000);
}

void PublishFences() {
  auto* mem = runtime::system::kernel_memory();
  for (const auto& slot : g_devs) {
    const uint32_t dev = slot.load();
    if (!dev) break;
    auto* d = mem->TranslateVirtual<uint8_t*>(dev);
    const uint32_t idp = Be32(d + xd_profile::kNull_fence_ptr);
    if (idp) PutBe32(mem->TranslateVirtual<uint8_t*>(idp), Be32(d + xd_profile::kNull_fence_value));
  }
}

void StartFences() {
  // Mode flux de commandes : le bloc de retour est ecrit par le lecteur (EVENT_WRITE_SHD / MEM_WRITE de l'anneau), a la place du GPU ;
  // le publier d'office laisserait D3D reutiliser anneau, tampons indirects et memoire dynamique avant leur lecture ; seul
  // NullGpuCompleteNow le fait, lecteur au repos. XD_PM4_FAKE_FENCE=1 rend l'ancienne publication permanente (mesure A/B).
  const char* fake = std::getenv("XD_PM4_FAKE_FENCE");
  if (XdFrontPm4Mode() && !(fake && fake[0] == '1')) return;
  // La publication dure autant que le processus (la file du tic, globale, survit a cette statique).
  static const auto timer = runtime::thread::HighResolutionTimer::CreateRepeating(FencePeriod(), PublishFences);
}

// Ajoute le peripherique a la liste (sans verrou : emplacements remplis dans l'ordre par echange atomique).
void AddDevice(uint32_t dev) {
  for (auto& slot : g_devs) {
    uint32_t seen = slot.load();
    if (seen == dev) return;
    if (!seen) {
      if (slot.compare_exchange_strong(seen, dev) || seen == dev) return;
    }
  }
}

runtime::system::object_ref<runtime::system::XHostThread> g_vblank;
void StartVblank(uint32_t dev) {
  g_vblank = runtime::system::object_ref<runtime::system::XHostThread>(
      new runtime::system::XHostThread(runtime::system::kernel_state(), 128 * 1024, 0, [dev]() {
        auto next = std::chrono::steady_clock::now();
        for (;;) {
          next += std::chrono::microseconds(16667);
          std::this_thread::sleep_until(next);
          auto* t = runtime::system::XThread::GetCurrentThread();
          t->SetActiveCpu(2);
          uint64_t args[] = {dev};
          runtime::system::kernel_state()->function_dispatcher()->ExecuteInterrupt(t->thread_state(), xd_profile::kNull_vblank_handler,
                                                                               args, 1);
        }
        return 0;
      }));
  g_vblank->set_name("native-vblank");
  g_vblank->Create();
}
}  // namespace

// Memorise le peripherique D3D invite et demarre les fils (premier appel avec un peripherique initialise).
void NullGpuAttach(uint32_t dev, uint8_t* base) {
  if (!dev || !base) return;
  // D3D n'a pas fini de s'initialiser tant que le pointeur de retour est nul : ne rien declencher avant.
  if (!Be32(base + dev + xd_profile::kNull_fence_ptr)) return;
  AddDevice(dev);
  // Le fil de vblank sert le premier peripherique initialise (celui de l'affichage ; le D3D invite n'a qu'un rappel d'interruption).
  if (!g_started.exchange(true)) {
    StartFences();
    StartVblank(dev);
  }
}

void NullGpuCompleteNow(uint8_t* base, uint32_t dev) {
  NullGpuAttach(dev, base);
  if (XdFrontPm4Mode())   // le jeu attend que le GPU ait fini : le lecteur doit avoir consomme ses commandes
    for (int i = 0; i < 2000 && !ngpu::Pm4ReaderIdle(); ++i) std::this_thread::sleep_for(std::chrono::microseconds(100));
  const uint32_t idp = Be32(base + dev + xd_profile::kNull_fence_ptr);
  if (idp) PutBe32(base + idp, Be32(base + dev + xd_profile::kNull_fence_value));
}

// ---- Rappels D3DDevice::InsertCallback (type 0 = immediat, 1 = differe), comme native_gpu/src/null_gpu.cpp (Dashboard) ----
// Sur la console, InsertCallback ecrit dans le tampon de commandes la fonction et son contexte puis une interruption du processeur de
// commandes : quand le GPU atteint ce point, la routine d'interruption de D3D appelle la fonction. Ici personne ne lit le tampon : sans ce
// relais un rappel n'est jamais appele. La bibliotheque NUI de Kinect Adventures! (sub_82D24290) enchaine ainsi sa chaine de suivi : sans
// rappel elle n'en inserait qu'un et attendait pour toujours. Un seul fil execute les rappels, dans l'ordre d'insertion (celui du GPU).
namespace {
struct GpuCallback {
  uint32_t type, fn, context;
};
std::mutex g_cb_mu;
std::condition_variable g_cb_cv;
std::deque<GpuCallback> g_cb_queue;
bool g_cb_started = false;
runtime::system::object_ref<runtime::system::XHostThread> g_cb_thread;

void CallbackLoop() {
  auto* ks = runtime::system::kernel_state();
  auto* t = runtime::system::XThread::GetCurrentThread();
  uint64_t run = 0;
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
    if (++run <= 3 || run % 1000 == 0)
      RTLOG_INFO("native_gpu: rappel GPU #{} : type {} fonction {:08X} contexte {:08X}", run, cb.type, cb.fn, cb.context);
  }
}
}  // namespace

void NullGpuInsertCallback(uint32_t type, uint32_t fn, uint32_t context) {
  if (!fn) return;
  {
    std::lock_guard<std::mutex> lock(g_cb_mu);
    g_cb_queue.push_back({type, fn, context});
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
  g_cb_cv.notify_one();
}
}  // namespace ngpu

// Attentes de la XDK D3D (WaitFence, WaitDrain, WaitSecond) : crochets generes (adresses retrouvees par d3d_match.py).
#include "d3d_nullgpu_hooks.generated.inc"
