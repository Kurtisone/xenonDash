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
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <runtime/logging.h>

#include "occlusion.h"
#include "xd_front.h"
#include "xd_project.h"

namespace {
namespace oq = ngpu_core::occlusion;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kDevice = 0, kType = 4, kMaxTiles = 30;   // D3DQuery : peripherique, nature
// D3DQuery : compteurs par bande, nombre de bandes. Deux dispositions selon la XDK :
//  - 11775 : compteurs a +28, bandes a +148 ; Issue(fin) pose le marqueur dans la ZPass de la fin (+16, +20) ; +24 = fence de la fin ;
//  - 4802 : compteurs a +24, bandes a +144 ; Issue(debut) pose le marqueur dans les quatre premiers mots (Total, ZFail) de chaque enregistrement,
//    et GetData lit « pas pret » tant que les quatre le portent.
struct Layout {
  uint32_t buffers, tiles;
  bool begin_marked;
};
constexpr Layout kEndMarked{28, 148, false}, kBeginMarked{24, 144, true};
constexpr uint32_t kOcclusion = 9, kIssueEnd = 1, kIssueBegin = 2;
constexpr auto kPatience = std::chrono::milliseconds(100);
constexpr uint32_t kGiveUp = 3;

// Meme calcul que GetData : adresse du jeu -> adresse physique.
uint32_t Physical(uint32_t address) { return (((address >> 20) + 512) & 0x1000) + (address & 0x1FFFFFFF); }

struct Pending {
  uint32_t serial;
  Clock::time_point issued;
  bool begin_marked;
};
std::mutex g_mutex;
std::unordered_map<uint32_t, Pending> g_pending;   // adresse physique des compteurs -> derniere fin de requete
uint32_t g_serial = 0, g_timeouts_in_a_row = 0;
uint64_t g_answers = 0, g_hidden = 0, g_timeouts = 0;
double g_wait_ms = 0;
bool g_seen = false, g_immediate = false;
std::unordered_map<uint32_t, uint64_t> g_open;   // flux PM4 : adresse du debut -> dessins ignores a ce moment-la
bool Off() {
  static const bool off = [] { const char* e = std::getenv("XD_OCCLUSION"); return e && e[0] == '0'; }();
  return off;
}
// Disposition 4802 si +24 designe un enregistrement que Issue(debut) a marque (en 11775, +24 est une fence : jamais une adresse physique).
Layout QueryLayout(uint8_t* base, uint32_t query) {
  const uint32_t buffer = RT_LOAD_U32(query + kBeginMarked.buffers);
  if (buffer < 0xA0000000) return kEndMarked;
  const uint8_t* counters = XdFrontPhysical(Physical(buffer));
  if (!counters) return kEndMarked;
  for (uint32_t i = 0; i < 4; ++i) {
    uint32_t word;
    std::memcpy(&word, counters + 4 * i, 4);
    if (word != oq::BigEndian(oq::kNotReady)) return kEndMarked;
  }
  return kBeginMarked;
}

// Compteurs d'une bande a la fin d'une requete 4802 : tout a zero (GetData de 16 octets rend aussi Total, +0/+4) ; seule la derniere bande
// garde le marqueur pose au debut.
void ArmBeginMarked(uint8_t* counters, bool last) {
  const uint32_t from = last ? oq::kEndPassA : 0;
  std::memset(counters + from, 0, 2 * oq::kRecordBytes - from);
}

// Reponse dans la derniere bande. En 4802 les jeux peuvent diviser les pixels visibles par Total (halos de Crackdown) ; le moteur ne compte que
// les echantillons visibles : Total = les memes, au moins 1 (rien de visible -> 0, sinon 1 ; pas de visibilite partielle). Les deux moities de
// Total sont ecrites d'un coup : leur arrivee publie la reponse.
void Publish(uint8_t* counters, uint32_t samples, bool begin_marked) {
  oq::Answer(counters, samples);
  if (!begin_marked) return;
  const uint32_t total = oq::LittleEndian(std::clamp(samples, 1u, 0x7FFFFFFFu));
  std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(counters)).store(total, std::memory_order_release);   // hote petit-boutiste : +4 = 0
  std::memset(counters + 8, 0, 8);
}
}  // namespace

// Apres D3DQuery::Issue (role QueryIssue).
void XdFrontOnQueryIssued(uint8_t* base, uint32_t query, uint32_t flags) {
  if (XdFrontPm4Mode()) return;   // le flux du jeu est lu et execute (Trials Fusion)
  if (!query || RT_LOAD_U32(query + kType) != kOcclusion) return;
  const bool off = Off();
  const uint32_t device = RT_LOAD_U32(query + kDevice);
  const Layout layout = QueryLayout(base, query);
  if (flags & kIssueBegin) {
    if (layout.begin_marked) {   // le debut vient de marquer les enregistrements : une reponse en retard ne doit plus l'effacer
      std::lock_guard<std::mutex> lock(g_mutex);
      const uint32_t tiles = std::min(RT_LOAD_U32(query + layout.tiles), kMaxTiles);
      for (uint32_t i = 0; i < tiles; ++i) g_pending.erase(Physical(RT_LOAD_U32(query + layout.buffers + 4 * i)));
    }
    if (!off) XdFrontRecordQuery(base, device, query, true, 0);
    return;
  }
  if (!(flags & kIssueEnd)) return;
  const uint32_t tiles = RT_LOAD_U32(query + layout.tiles);
  if (!tiles || tiles > kMaxTiles) return;
  uint8_t* last = nullptr;
  uint32_t key = 0;
  uint64_t id = 0;
  bool immediate, first = false;
  {
    // Sous le verrou : une reponse en retard a la fin precedente du meme objet ne peut plus passer apres le marqueur.
    std::lock_guard<std::mutex> lock(g_mutex);
    for (uint32_t i = 0; i < tiles; ++i) {
      const uint32_t buffer = RT_LOAD_U32(query + layout.buffers + 4 * i);
      uint8_t* counters = buffer ? XdFrontPhysical(Physical(buffer)) : nullptr;
      if (!counters) return;
      if (layout.begin_marked)
        ArmBeginMarked(counters, i + 1 == tiles);
      else
        oq::Arm(counters, i + 1 == tiles);
      last = counters;
      key = Physical(buffer);
    }
    immediate = off || g_immediate;
    if (immediate) {
      Publish(last, oq::kVisible, layout.begin_marked);
    } else {
      g_pending[key] = {++g_serial, Clock::now(), layout.begin_marked};
      id = uint64_t(g_serial) << 32 | key;
      first = !g_seen;
      g_seen = true;
    }
  }
  if (immediate) return;
  if (!XdFrontRecordQuery(base, device, query, false, id)) XdFrontQueryAnswer(id, oq::kVisible);
  if (first) XdFrontWakeRenderer();   // le fil de rendu releve desormais les reponses pendant ses attentes
}

// Flux PM4 (jeux non reconnus par le matcher D3D) : les bornes sont les evenements eux-memes, une reponse par enregistrement de fin (une par
// bande en rendu tuile, le D3D les additionne).
bool XdFrontPm4Query(uint32_t address) {
  if (Off() || !address) return false;
  uint8_t* record = XdFrontPhysical(address);
  if (!record) return false;
  static std::atomic<bool> announced{false};
  if (!announced.exchange(true)) RTLOG_INFO("native_gpu pm4: premier EVENT_WRITE_ZPD (compteurs {:08X}) : requetes d'occlusion comptees par le moteur", address);
  uint64_t id = 0;
  bool first = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto open = g_open.find(address + oq::kRecordBytes);
    if (open == g_open.end() && !oq::Marked(record)) {   // debut
      std::memset(record, 0, oq::kRecordBytes);
      g_open[address] = XdFrontPm4SkippedDraws();
      if (!g_immediate) XdFrontPm4RecordQuery(address, true, 0);
      return true;
    }
    const bool complete = open != g_open.end() && open->second == XdFrontPm4SkippedDraws();
    if (open != g_open.end()) g_open.erase(open);
    oq::ArmEnd(record);
    if (complete && !g_immediate) {
      g_pending[address] = {++g_serial, Clock::now(), false};
      id = uint64_t(g_serial) << 32 | address;
      if (!XdFrontPm4RecordQuery(address + oq::kRecordBytes, false, id)) {
        g_pending.erase(address);
        id = 0;
      }
    }
    if (!id) {
      oq::Answer(record, oq::kVisible);
      return true;
    }
    first = !g_seen;
    g_seen = true;
  }
  if (first) XdFrontWakeRenderer();
  return true;
}

void XdFrontQueryAnswer(uint64_t id, uint32_t samples) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto it = g_pending.find(uint32_t(id));
  if (it == g_pending.end() || it->second.serial != uint32_t(id >> 32)) return;   // relancee depuis, ou deja repondue
  if (uint8_t* counters = XdFrontPhysical(uint32_t(id))) Publish(counters, samples, it->second.begin_marked);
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
    if (uint8_t* counters = XdFrontPhysical(entry.first)) Publish(counters, oq::kVisible, entry.second.begin_marked);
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
