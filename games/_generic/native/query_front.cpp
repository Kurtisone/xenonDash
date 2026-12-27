// Requetes d'occlusion D3D9 (« combien de pixels de cet objet sont visibles ? »).
//
// D3DQuery::Issue demande au GPU d'ecrire ses compteurs dans la memoire du jeu (EVENT_WRITE_ZPD). Les commandes du jeu ne sont pas executees :
// les deux bornes de la requete prennent leur place parmi les dessins enregistres (XdFrontRecordQuery), le moteur compte (Renderer::
// BeginOcclusionQuery) et la reponse est ecrite dans les compteurs quand le GPU a fini l'image. D'ici la, GetData lit « pas pret », comme
// sur la console.
//
// Sans reponse, Unreal Engine 3 dessine l'objet mais ne le note pas affiche (LastRenderTime) et cesse au bout d'une seconde d'animer son squelette
// (avatar de Kinect Adventures! fige). Une requete doit donc toujours finir : « visible » quand la mesure manque.
//
// Un jeu qui attend une reponse avant son Swap attend une image jamais confiee : apres kPatience, « visible » ; apres kGiveUp delais de suite,
// toutes les requetes repondent « visible » aussitot. XD_OCCLUSION=0 : ce mode des le depart (comparaison).
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

#include <runtime/logging.h>

#include "occlusion.h"
#include "xd_front.h"
#include "xd_project.h"

namespace {
namespace oq = ngpu_core::occlusion;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kDevice = 0, kType = 4, kBuffers = 28, kTiles = 148, kMaxTiles = 30;   // D3DQuery : nature, compteurs par bande, nombre de bandes
constexpr uint32_t kOcclusion = 9, kIssueEnd = 1, kIssueBegin = 2;
constexpr auto kPatience = std::chrono::milliseconds(100);
constexpr uint32_t kGiveUp = 3;

// Meme calcul que GetData : adresse du jeu -> adresse physique.
uint32_t Physical(uint32_t address) { return (((address >> 20) + 512) & 0x1000) + (address & 0x1FFFFFFF); }

struct Pending {
  uint32_t serial;
  Clock::time_point issued;
};
std::mutex g_mutex;
std::unordered_map<uint32_t, Pending> g_pending;   // adresse physique des compteurs -> derniere fin de requete
uint32_t g_serial = 0, g_timeouts_in_a_row = 0;
uint64_t g_answers = 0, g_hidden = 0, g_timeouts = 0;
double g_wait_ms = 0;
bool g_seen = false, g_immediate = false;
}  // namespace

// Apres D3DQuery::Issue (role QueryIssue).
void XdFrontOnQueryIssued(uint8_t* base, uint32_t query, uint32_t flags) {
  if (XdFrontPm4Mode()) return;   // le flux du jeu est lu et execute (Trials Fusion)
  if (!query || RT_LOAD_U32(query + kType) != kOcclusion) return;
  static const bool off = [] { const char* e = std::getenv("XD_OCCLUSION"); return e && e[0] == '0'; }();
  const uint32_t device = RT_LOAD_U32(query + kDevice);
  if (flags & kIssueBegin) {
    if (!off) XdFrontRecordQuery(base, device, query, true, 0);
    return;
  }
  if (!(flags & kIssueEnd)) return;
  const uint32_t tiles = RT_LOAD_U32(query + kTiles);
  if (!tiles || tiles > kMaxTiles) return;
  uint8_t* last = nullptr;
  uint32_t key = 0;
  uint64_t id = 0;
  bool immediate, first = false;
  {
    // Sous le verrou : une reponse en retard a la fin precedente du meme objet ne peut plus passer apres le marqueur.
    std::lock_guard<std::mutex> lock(g_mutex);
    for (uint32_t i = 0; i < tiles; ++i) {
      const uint32_t buffer = RT_LOAD_U32(query + kBuffers + 4 * i);
      uint8_t* counters = buffer ? XdFrontPhysical(Physical(buffer)) : nullptr;
      if (!counters) return;
      oq::Arm(counters, i + 1 == tiles);
      last = counters;
      key = Physical(buffer);
    }
    immediate = off || g_immediate;
    if (immediate) {
      oq::Answer(last, oq::kVisible);
    } else {
      g_pending[key] = {++g_serial, Clock::now()};
      id = uint64_t(g_serial) << 32 | key;
      first = !g_seen;
      g_seen = true;
    }
  }
  if (immediate) return;
  if (!XdFrontRecordQuery(base, device, query, false, id)) XdFrontQueryAnswer(id, oq::kVisible);
  if (first) XdFrontWakeRenderer();   // le fil de rendu releve desormais les reponses pendant ses attentes
}

void XdFrontQueryAnswer(uint64_t id, uint32_t samples) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto it = g_pending.find(uint32_t(id));
  if (it == g_pending.end() || it->second.serial != uint32_t(id >> 32)) return;   // relancee depuis, ou deja repondue
  if (uint8_t* counters = XdFrontPhysical(uint32_t(id))) oq::Answer(counters, samples);
  g_wait_ms += std::chrono::duration<double, std::milli>(Clock::now() - it->second.issued).count();
  g_pending.erase(it);
  g_timeouts_in_a_row = 0;
  g_hidden += samples == 0;
  if (++g_answers == 1 || g_answers % 20000 == 0)
    RTLOG_INFO("native_gpu: requetes d'occlusion : {} reponses, {} objets caches, {} delais, {:.1f} ms de la fin a la reponse", g_answers, g_hidden,
               g_timeouts, g_wait_ms / double(g_answers));
}

void XdFrontQueryTimeouts() {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto limit = Clock::now() - kPatience;
  const uint64_t before = g_timeouts;
  std::erase_if(g_pending, [&](const auto& entry) {
    if (entry.second.issued > limit) return false;
    if (uint8_t* counters = XdFrontPhysical(entry.first)) oq::Answer(counters, oq::kVisible);
    ++g_timeouts;
    return true;
  });
  if (g_timeouts == before) return;
  if (++g_timeouts_in_a_row == kGiveUp && !g_immediate) {
    g_immediate = true;
    RTLOG_WARN("native_gpu: requetes d'occlusion attendues avant le Swap : reponse « visible » immediate desormais");
  }
}

std::chrono::microseconds XdFrontQueryPause(bool on_gpu) {
  if (on_gpu) return std::chrono::microseconds(250);
  std::lock_guard<std::mutex> lock(g_mutex);
  return std::chrono::microseconds(g_seen && !g_immediate ? 10000 : 0);
}
