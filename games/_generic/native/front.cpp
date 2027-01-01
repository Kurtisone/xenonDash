// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - facade de rendu natif GENERIQUE (recompilateur generique, games/_generic) sur le noyau ngpu_core.
//
// Generalisation de la facade de l'ancienne recette de Skate (git 284759cb:games/45410813/native/front.cpp, elle-meme reprise de la couche D3D native de Skate1Native,
// Kurtisone/Skate1Recompiled, GPL-3.0, commit 81805f51). Tout ce qui est propre a un jeu vient du profil genere par
// tools/recipe_build.py a partir de tools/d3d_match.py (d3d_profile.generated.h, d3d_hooks.generated.inc) : adresses des fonctions
// D3D, decalages. L'adresse du D3DDevice est capturee a l'execution : r3 d'une methode du peripherique retrouvee a haute confiance
// (seules celles-la sont crochetees), acceptee quand deux appels de suite donnent le meme pointeur plausible.
// La disposition de l'ombre du peripherique vient du profil (xenos::DeviceLayout, lue dans le code du jeu par d3d_match.py) : chaque
// appel enregistre un instantane CANONIQUE (ngpu_core/src/device_layout.h). Les jeux qui ecrivent leurs constantes de shaders
// directement dans le tampon de commandes (GpuBeginShaderConstantF4) sont suivis par un crochet sur cette fonction.
// Aucune heuristique de jeu : pas d'image elargie, pas de minicarte, pas de plage de pitch de scene (echelle de rendu 1).
// Reprise de la couche d'origine, adaptee a ngpu_core :
//  - le moteur est `native_gpu::Core` (peripherique plume + Renderer + source de shaders) ;
//  - les shaders viennent du cache XenosRecomp compile avec le jeu (StaticShaderProvider), cles de microcode ;
//  - le profil (adresses D3D, listes de shaders d'interface) est celui de d3d_profile.toml (d3d_profile.generated.h) ;
//  - aucune emulation GPU : pas de plugin xenos, un GPU nul (null_gpu.cpp) et un presentateur Vulkan direct (vk_backend).
// Les appels D3D (dessins, effacements, resolves) sont enregistres au fil de l'image puis rendus par un fil a part au Swap :
// sur la console le GPU ne lit sommets, indices et textures que lorsqu'il execute l'image.

#include <algorithm>
#include <bitset>
#include <array>
#include <atomic>
#include <bit>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include <chrono>
#include <set>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <dlfcn.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/mman.h>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <runtime/ui/flags.h>
#include <runtime/cvar.h>
#include <runtime/graphics/native_guest_renderer.h>
#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/memory.h>
#include <runtime/runtime.h>

#include "d3d_profile.generated.h"
#include "device.h"
#include "device_layout.h"
#include "xenos_decode.h"
#include "xd_project.h"
#include "ngpu.h"
#include "register_store.h"
#include "resolve_target.h"
#include "frame_pace.h"
#include "shader_cache.h"
#include "static_shader_provider.h"
#include "vk_backend.h"
#include "xd_front.h"
#include "frame_arena.h"
#include "state_blocks.h"
#include "gpu_stream.h"
#include "nui_commands.h"
#include "pm4_gpu.h"
#include "runtime_translate.h"
#include "xd_mode.generated.h"
#include <runtime/kernel/xboxkrnl/threading.h>

namespace ng = native_gpu;

RTCVAR_DEFINE_INT32(native_gpu_aspect, 16, "Generic",
                     "Picture width for a height of 9: 16 is the game's own, 21 and 32 show more on the sides")
    .range(16, 32)
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);
RTCVAR_DEFINE_INT32(native_gpu_stats_seconds, 10, "Generic",
                     "Log frame rate and native renderer time every this many seconds (0 = off)");
RTCVAR_DEFINE_INT32(native_gpu_gamma, 116,
                     "Generic", "Display ramp approximated by a power until the game's own ramp is read, in hundredths (116 = 1.16, 100 = none)");
RTCVAR_DEFINE_STRING(native_gpu_dump_path, "", "Generic",
                      "Write the presented frame to this PPM file (see native_gpu_dump_frame)");
RTCVAR_DEFINE_INT32(native_gpu_dump_frame, 0, "Generic", "Frame number to write to native_gpu_dump_path (0 = none)");

namespace ngpu {
// HUD de XAM recompile (boites de message, Guide, notifications : native_gpu/src/hud_front.cpp), lie seulement quand le jeu heberge XAM
// (XD_XAM) : symbole faible, nul sinon. Superpose l'overlay du HUD a l'image du jeu (pixels A2B10G10R10) dans `out` ; faux sans rien
// ecrire si le HUD n'a rien a montrer.
bool HudComposite(const uint32_t* pixels, uint32_t w, uint32_t h, std::vector<uint32_t>& out) __attribute__((weak));
bool Verbose() { return std::getenv("DASH_NGPU_VERBOSE") != nullptr; }
bool Observe() { return false; }
bool Enabled() { return true; }
void NullGpuAttach(uint32_t dev, uint8_t* base);
}  // namespace ngpu

namespace {

// Peripheriques D3D invites : captures a l'execution (aucune adresse generique). Un jeu peut en piloter plusieurs a la fois depuis
// plusieurs fils (Kinect Adventures! : le peripherique d'affichage sur son fil de rendu, un second sur le fil principal des que la
// bibliotheque NUI tourne) : chacun a son propre enregistrement (DeviceRec, plus bas), tous sous g_rec_mutex.
thread_local uint32_t t_device_candidate = 0;

// Disposition de l'ombre du peripherique du jeu (profil genere).
const xenos::DeviceLayout& Layout() {
  static const xenos::DeviceLayout layout = [] {
    xenos::DeviceLayout l;
    l.fetch_constants = xd_profile::kLayout_fetch_constants;
    l.vertex_constants = xd_profile::kLayout_vertex_constants;
    l.pixel_constants = xd_profile::kLayout_pixel_constants;
    l.vertex_bool_constants = xd_profile::kLayout_vertex_bool_constants;
    l.pixel_bool_constants = xd_profile::kLayout_pixel_bool_constants;
    for (int g = 0; g < 7; ++g) l.register_groups[g] = xd_profile::kLayout_register_groups[g];
    l.index_buffer = xd_profile::kLayout_index_buffer;
    l.pixel_shader = xd_profile::kLayout_pixel_shader;
    l.vertex_shader = xd_profile::kLayout_vertex_shader;
    return l;
  }();
  return layout;
}

bool Trace() {
  static const bool on = std::getenv("XD_NGPU_TRACE") != nullptr;
  return on;
}

// Un D3DDevice plausible : aligne, dans la memoire invitee adressable par le jeu, et dont le pointeur de retour du GPU (ecrit par
// l'initialisation de D3D) est nul ou lui-meme un pointeur invite.
bool PlausibleDevice(uint8_t* base, uint32_t device) {
  if (device < 0x10000 || device >= 0xF0000000u || (device & 3)) return false;
  const uint32_t fence = RT_LOAD_U32(device + xd_profile::kNull_fence_ptr);
  return fence == 0 || (fence >= 0x10000 && !(fence & 3));
}

// ---- constantes ecrites par le jeu dans le tampon de commandes (GpuBeginShaderConstantF4) ----
// La fonction reserve le paquet et rend l'adresse ou le jeu ecrit ensuite `count` vecteurs : ils sont relus au prochain appel D3D
// suivi (le jeu les a ecrits entre-temps) et recouvrent, registre par registre, les constantes de l'ombre dans l'instantane.
struct PendingConstants {
  uint32_t address, start, count;
  bool pixel;
};

// ---- enregistrement de l'image, par peripherique ----
struct DeferredCall {
  enum class Kind { kDraw, kClear, kResolve, kQueryBegin, kQueryEnd } kind;
  size_t state;  // decalage, dans l'arene de l'image, de la table des blocs de l'ombre (state_blocks.h)
  ng::DrawCall draw;
  ng::ClearCall clear;
  ng::ResolveCall resolve;
  size_t inline_vertices = SIZE_MAX;
  size_t inline_indices = SIZE_MAX;
  size_t vs_physical = SIZE_MAX;  // copie : D3D repatche le microcode pour chaque disposition de sommets
  uint32_t resolve_bpp = 0;       // Resolve : octets par pixel de la texture de destination (0 : format non lu)
  uint32_t resolve_endian = 2;    // Resolve : endianness de la texture de destination (constante de fetch, bits 6-7 du mot 1)
  uint32_t lr = 0;                // adresse de retour invitee de l'appel (diagnostic)
  bool exports_memory = false;    // dessin dont un shader ecrit eA (memexport)
  uint32_t query = 0;             // requete d'occlusion : objet D3DQuery
  uint64_t query_id = 0;          // ... et reponse attendue (query_front.cpp)
  bool late_exports = false;      // ... par le D3D : resultats recopies en memoire invitee a l'image suivante (RenderDeferredCalls)
};
using StateRecorder = xd_front::StateRecorder<xenos::kCanonicalStateSize>;
using StateAssembler = xd_front::StateAssembler<xenos::kCanonicalStateSize>;
std::atomic<uint64_t> g_recording_serial{0};
struct Frame {
  std::vector<DeferredCall> calls;
  xd_front::Arena arena;
  uint64_t serial = ++g_recording_serial;   // un par enregistrement : les blocs d'etat d'un autre sont a recopier
  uint32_t front_buffer = 0;
  uint32_t watch_stamp = 0;   // cachet du surveillant d'ecritures quand le lecteur PM4 a termine l'image (mesure du risque Swap a 1 image)
  bool dump = false;
  bool tiled = false;         // BeginTiling de plusieurs tuiles vu dans l'image (ResolveCall::tiled)
  // Flux PM4 : image confiee en morceaux (Pm4HandOver). `ticket` : numero du morceau, rendu au lecteur du flux quand la memoire du jeu est lue.
  uint64_t ticket = 0;
  bool part = false;          // la suite de l'image arrive
  bool after_fence = false;   // le jeu a pu reecrire sa memoire depuis le morceau precedent
  // Travail des peripheriques qui ne presentent pas (NUI) enregistre depuis le Swap precedent : rendu avant l'image, dans l'ordre.
  std::vector<Frame> before;
};
xd_front::FrameBuffers<DeferredCall> g_frame_buffers;
// Image vide pour la suite de l'enregistrement, de la taille de `last`, l'image que l'on vient d'emporter.
Frame NextFrame(const Frame& last) {
  Frame next;
  const size_t calls = last.calls.size(), bytes = last.arena.size();
  g_frame_buffers.Take(next.calls, next.arena, calls + calls / 4, bytes + bytes / 4);
  return next;
}
// Image rendue : ses tampons serviront aux suivantes.
void RecycleFrame(Frame& frame) {
  for (Frame& other : frame.before) RecycleFrame(other);
  frame.before.clear();
  g_frame_buffers.Give(std::move(frame.calls), std::move(frame.arena));
}
// Dessin a sommets en ligne ouvert par BeginVertices (voir CloseInlineDraw).
struct InlineDraw {
  bool open = false;
  size_t state = 0;
  uint32_t vertices = 0, primitive = 0, count = 0, stride = 0, vs = 0, ps = 0;
  // BeginIndexedVertices (DrawIndexedVerticesUP en deux temps) : indices ecrits par le jeu apres le DRAW_INDX, `count` = nombre de sommets.
  uint32_t indices = 0, index_count = 0, base_vertex = 0;
  bool indices_32bit = false;
  int32_t tile = -1;   // predication a l'ouverture (CurrentTile) : l'enregistrement a lieu a l'appel suivant, apres le SetPredication de la tuile suivante
};
struct DeviceRec {
  uint32_t device = 0;
  bool swaps = false;  // a deja appele Swap : peripherique d'affichage
  Frame recording;
  StateRecorder state;   // dernier etat enregistre : seuls ses blocs changes vont dans l'arene
  InlineDraw inl;
  std::vector<PendingConstants> pending;
  uint8_t gpu_constants[2][256 * 16] = {};   // [0] sommets, [1] pixels : octets invites
  uint32_t gpu_first[2] = {256, 256}, gpu_last[2] = {0, 0};   // plage de registres deja ecrits par cette voie
  uint64_t constant_sets = 0;
  uint64_t resolves = 0;
  uint64_t dropped = 0;  // enregistrements abandonnes faute de Swap pour les emporter (borne memoire)
  uint32_t stack[10] = {};   // XD_DRAWSTACK : adresses de retour du dernier appel de dessin, la plus proche d'abord
  // Shader de sommets charge en ligne (gpu_stream.h) : objet concerne et microcode corrige ; vide : l'objet fait foi.
  uint32_t stream_end = 0;   // fin du flux deja lue
  uint32_t stream_lo = 0, stream_hi = 0;   // pages engagees autour d'elle : la suite n'est lue d'un trait que dans la meme allocation
  uint32_t inline_vs = 0;
  std::vector<uint8_t> inline_microcode;
};
std::mutex g_rec_mutex;
std::map<uint32_t, std::unique_ptr<DeviceRec>> g_recs;
std::set<uint32_t> g_command_buffer_devices;   // peripheriques entre BeginCommandBuffer et EndCommandBuffer (sous g_rec_mutex)
DeviceRec* g_cur = nullptr;   // peripherique de l'appel en cours : valable seulement sous g_rec_mutex

// Enregistrement du peripherique (cree au premier appel), sous g_rec_mutex.
DeviceRec& Rec(uint32_t device) {
  std::unique_ptr<DeviceRec>& rec = g_recs[device];
  if (!rec) {
    rec = std::make_unique<DeviceRec>();
    rec->device = device;
  }
  return *rec;
}

void FlushPendingConstants(uint8_t* base) {
  for (const PendingConstants& p : g_cur->pending) {
    if (p.start >= 256 || !p.address) continue;
    const uint32_t count = std::min(p.count, 256 - p.start);
    std::memcpy(g_cur->gpu_constants[p.pixel] + 16 * p.start, base + p.address, 16 * count);
    g_cur->gpu_first[p.pixel] = std::min(g_cur->gpu_first[p.pixel], p.start);
    g_cur->gpu_last[p.pixel] = std::max(g_cur->gpu_last[p.pixel], p.start + count);
  }
  g_cur->pending.clear();
}

runtime::memory::Memory* g_memory = nullptr;
std::unique_ptr<ng::Core> g_core;
ng::Renderer* g_renderer = nullptr;

// ---- surveillance des ecritures dans la memoire physique (une page de 4 Ko = un bit) ----
// Mesure (mode PM4, le fil de rendu lit la memoire invitee apres le lecteur) : textures / tampons dont une page a ete ecrite APRES la fin de
// l'image en cours de rendu (cachet de l'image < cachet de la page) au moment ou le fil de rendu les teste.
std::atomic<uint32_t> g_render_stamp{0};
std::atomic<uint64_t> g_dirty_checks{0}, g_dirty_true{0}, g_dirty_late{0}, g_dirty_late_render{0};
std::atomic<std::thread::id> g_render_tid{};   // fil de rendu : ses propres ecritures dans la memoire invitee (copies) ne comptent pas
class PhysicalWriteWatcher : public ng::WriteWatcher {
 public:
  explicit PhysicalWriteWatcher(runtime::memory::Memory* memory) : memory_(memory) {
    handle_ = memory_->RegisterPhysicalMemoryInvalidationCallback(&OnWrite, this);
    if (const char* trace = std::getenv("XD_WRITETRACE")) {   // diagnostic : "adresse:taille" (hex) physique, premieres ecritures + pile hote
      unsigned long lo = 0, size = 0;
      if (std::sscanf(trace, "%lx:%lx", &lo, &size) == 2 && size) {
        trace_lo_ = uint32_t(lo), trace_hi_ = uint32_t(lo + size);
        memory_->EnablePhysicalMemoryAccessCallbacks(trace_lo_, size, true, false);
        RTLOG_INFO("[writetrace] surveille {:08X}-{:08X}", trace_lo_, trace_hi_);
      }
    }
  }
  ~PhysicalWriteWatcher() override { memory_->UnregisterPhysicalMemoryInvalidationCallback(handle_); }

  uint32_t Watch(uint32_t address, uint32_t size) override {
    // Les ecritures avant ce cachet sont dans ce que l'appelant lit ensuite ; les suivantes (pages protegees d'abord) ont un
    // numero plus recent.
    const uint32_t stamp = sequence_.load(std::memory_order_acquire);
    memory_->EnablePhysicalMemoryAccessCallbacks(address, size, true, false);
    return stamp;
  }

  uint32_t Stamp() const { return sequence_.load(std::memory_order_acquire); }
  // Ecriture faite par l'hote (export memoire, relecture de copie) : invisible aux rappels d'acces, signalee ici.
  void Written(uint32_t address, uint32_t size) { OnWrite(this, address, size, false); }

  // Page ecrite depuis le Watch qui a rendu `stamp` (sans le diagnostic de Dirty).
  bool Changed(uint32_t address, uint32_t stamp) const { return pages_[(address & 0x1FFFFFFF) >> 12].load(std::memory_order_relaxed) > stamp; }

  bool Dirty(uint32_t address, uint32_t size, uint32_t stamp) override {
    if (!size) return false;
    ++g_dirty_checks;
    const uint32_t first = (address & 0x1FFFFFFF) >> 12;
    const uint32_t last = std::min(kPages - 1, ((address & 0x1FFFFFFF) + size - 1) >> 12);
    for (uint32_t page = first; page <= last;) {
      if (blocks_[page >> 6].load(std::memory_order_relaxed) <= stamp) {
        page = (page | 63) + 1;
        continue;
      }
      const uint32_t written = pages_[page].load(std::memory_order_relaxed);
      if (written > stamp) {
        const uint32_t frame_stamp = g_render_stamp.load(std::memory_order_relaxed);
        ++g_dirty_true;
        if (frame_stamp && written > frame_stamp && writer_[page].load(std::memory_order_relaxed)) {
          ++g_dirty_late_render;   // page ecrite apres l'image par le fil de rendu lui-meme (copie vers la memoire invitee) : pas un risque
        } else if (frame_stamp && written > frame_stamp) {
          if (++g_dirty_late <= 20) RTLOG_INFO("native_gpu pm4: page {:08X} ecrite apres l'image rendue (page {} > image {}, plage {:08X}+{:X})", page << 12, written, frame_stamp, address, size);
        }
        return true;
      }
      ++page;
    }
    return false;
  }

 private:
  static constexpr uint32_t kPages = 0x20000000 >> 12;
  uint32_t trace_lo_ = 0, trace_hi_ = 0;
  std::atomic<uint32_t> trace_count_{0};

  static std::pair<uint32_t, uint32_t> OnWrite(void* context, uint32_t start, uint32_t length, bool) {
    auto* self = static_cast<PhysicalWriteWatcher*>(context);
    // Ne pas rendre (0, UINT32_MAX) : cela cesserait de surveiller les 4 Mo voisins.
    if (!length) return {start, 0};
    if (self->trace_hi_ && (start & 0x1FFFFFFF) < self->trace_hi_ && (start & 0x1FFFFFFF) + length > self->trace_lo_ && self->trace_count_++ < 2000) {
      void* frames[24];
      const int depth = backtrace(frames, 24);
      char** names = backtrace_symbols(frames, depth);
      std::string stack;
      for (int i = 0; i < depth; ++i) {
        const char* n = names ? names[i] : "?";
        if (const char* f = std::strstr(n, "sub_")) stack += std::string(" ") + std::string(f, std::strcspn(f, ") "));
      }
      RTLOG_INFO("[writetrace] ecriture {:08X}+{:X} fil {}{}", start, length, long(syscall(SYS_gettid)), stack);
      free(names);
    }
    const uint32_t sequence = self->sequence_.fetch_add(1, std::memory_order_acq_rel) + 1;
    const uint32_t first = (start & 0x1FFFFFFF) >> 12;
    const uint32_t last = std::min(kPages - 1, ((start & 0x1FFFFFFF) + length - 1) >> 12);
    for (uint32_t page = first; page <= last; ++page) {
      self->pages_[page].store(sequence, std::memory_order_relaxed);
      self->writer_[page].store(std::this_thread::get_id() == g_render_tid.load(), std::memory_order_relaxed);
      self->blocks_[page >> 6].store(sequence, std::memory_order_relaxed);
    }
    return {start, length};
  }

  runtime::memory::Memory* memory_;
  void* handle_ = nullptr;
  std::atomic<uint32_t> sequence_{1};
  std::array<std::atomic<uint32_t>, kPages> pages_{};
  std::array<std::atomic<bool>, kPages> writer_{};   // derniere ecriture faite par le fil de rendu
  std::array<std::atomic<uint32_t>, kPages / 64> blocks_{};
};
std::unique_ptr<PhysicalWriteWatcher> g_watcher;
// Memoire invitee ecrite par le rendu (exports, copies de resolutions) ; a appeler apres l'ecriture.
void HostWrote(uint32_t address, uint32_t size) {
  if (g_watcher) g_watcher->Written(address, size);
}

// ---- registre des shaders ----
// Skate construit ses objets shader en place (CreateVertexShader/CreatePixelShader : objet, taille, &info, info[0] = conteneur).
// A ce moment le conteneur est intact et son microcode est celui des archives ; on cle l'objet par le XXH3 du microcode
// (XENOS_RECOMP_MICROCODE_KEY) et on le retient par adresse pour SetVertexShader/SetPixelShader.
struct ShaderObject {
  uint64_t key = 0;             // 0 : absent du cache
  uint32_t physical_size = 0;   // taille de la partie physique (constantes litterales puis microcode)
  uint32_t microcode_offset = 0, microcode_dwords = 0;   // microcode dans la partie physique
  bool exports = false;   // le microcode ecrit eA (memexport)
};
std::mutex g_shader_mutex;
std::unordered_map<uint32_t, ShaderObject> g_objects;
std::unordered_map<uint64_t, std::vector<uint8_t>> g_containers;  // cle -> conteneur (virtuel + physique), copie
std::unordered_set<uint64_t> g_known;                              // cles du cache de shaders, et traduits pendant la partie
std::mutex g_known_mutex;                                          // g_known grandit pendant la partie (jamais pris avec un autre dedans)
std::unordered_set<uint64_t> g_missing_logged;

bool Known(uint64_t key) {
  std::lock_guard<std::mutex> lock(g_known_mutex);
  return g_known.count(key) != 0;
}

const uint8_t* FindShaderContainer(uint64_t key) {
  std::lock_guard<std::mutex> lock(g_shader_mutex);
  auto it = g_containers.find(key);
  return it == g_containers.end() ? nullptr : it->second.data();
}

// Microcode d'un shader absent du cache : conteneur ecrit dans le cache utilisateur (xd_profile::kMissingShaderDir) pour qu'une
// reconstruction l'ajoute (boucle « jouer -> reconstruire », docs/jeux.md) ; le dessin correspondant est saute.
// `sub` : sous-dossier (« nui » : cache des tampons de commandes de la NUI).
void DumpMissingShader(uint64_t hash, bool pixel, const uint8_t* data, size_t size, const char* sub = "") {
  if (!xd_profile::kMissingShaderDir[0]) return;
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::path(xd_profile::kMissingShaderDir) / sub;
  std::filesystem::create_directories(dir, ec);
  char name[64];
  std::snprintf(name, sizeof(name), "%016llX_%s.bin", static_cast<unsigned long long>(hash), pixel ? "ps" : "vs");
  const std::filesystem::path path = dir / name;
  if (std::filesystem::file_size(path, ec) == size && !ec) return;     // autre taille : fichier tronque, a refaire
  // nom definitif une fois complet : un fichier tronque (jeu tue, disque plein) ferait echouer toutes les reconstructions
  const std::string part = path.string() + ".part";
  FILE* f = std::fopen(part.c_str(), "wb");
  if (!f) return;
  const bool written = std::fwrite(data, 1, size, f) == size;
  if (std::fclose(f) == 0 && written) std::filesystem::rename(part, path, ec);
  else std::filesystem::remove(part, ec);
}


// Shader absent du cache : traduit tout de suite (runtime_translate.h) ; faux si ce n'est pas possible (le dessin sera saute, le
// microcode garde pour la reconstruction, comme avant).
bool TranslateNow(uint64_t key, bool pixel, const std::vector<uint8_t>& container) {
  if (!g_core || !xd_translate::Available()) return false;
  std::vector<uint8_t> spirv;
  const bool ok = xd_translate::Translate(key, container, spirv);
  static std::atomic<uint32_t> translated{0}, refused{0};
  const uint32_t n = ++(ok ? translated : refused);
  if (n == 1)   // stderr : repris par le journal de session du Dashboard (journal du jeu : bin/logs)
    std::fprintf(stderr, "[ngpu] shader %016llX %s\n", static_cast<unsigned long long>(key),
                 ok ? "compile par le jeu : traduit pendant la partie" : "absent du cache : traduction pendant la partie refusee");
  if (!ok) return false;
  g_core->shaders().AddBlob(key, std::move(spirv));
  {
    std::lock_guard<std::mutex> lock(g_known_mutex);
    g_known.insert(key);
  }
  if (n <= 10 || n % 50 == 0) RTLOG_INFO("native_gpu: {} shader {:016X} traduit pendant la partie ({} au total)", pixel ? "pixel" : "vertex", key, n);
  return true;
}

// ---- microcode : cle sans les lectures de sommets ----
// D3D reecrit les instructions vfetch d'un vertex shader quand il le charge (registres, swizzles, constante de fetch) : le microcode que voit le
// GPU n'a plus la cle XXH3 du conteneur du jeu. Les autres mots sont identiques : la cle « masquee » (instructions de fetch des blocs exec mises
// a zero) rattache le microcode charge au conteneur d'origine.
std::vector<uint8_t> UcodeBytes(const uint32_t* ucode, uint32_t dwords) {   // mots hote -> octets invites (grand boutisme)
  std::vector<uint8_t> bytes(size_t(dwords) * 4);
  for (uint32_t i = 0; i < dwords; ++i) {
    const uint32_t w = ucode[i];
    bytes[4 * i] = uint8_t(w >> 24);
    bytes[4 * i + 1] = uint8_t(w >> 16);
    bytes[4 * i + 2] = uint8_t(w >> 8);
    bytes[4 * i + 3] = uint8_t(w);
  }
  return bytes;
}
uint64_t MaskedUcodeKey(std::vector<uint8_t> bytes) {   // `bytes` : microcode en grand boutisme
  const uint32_t dwords = uint32_t(bytes.size() / 4);
  ngpu::ForEachExecBlock(bytes.data(), dwords, [&](uint32_t address, uint32_t count, uint32_t sequence) {
    for (uint32_t i = 0; i < count; ++i) {
      if (!((sequence >> (2 * i)) & 1)) continue;   // instruction ALU
      const uint32_t at = (address + i) * 3;
      if (at + 3 <= dwords) std::memset(bytes.data() + 4 * at, 0, 12);
    }
    return true;
  });
  return XXH3_64bits(bytes.data(), bytes.size());
}
std::unordered_map<uint64_t, uint64_t> g_vs_masked;   // cle masquee -> cle d'origine (shaders de sommets crees par le jeu et connus), sous g_shader_mutex

// `physical` : adresse de la partie physique quand le jeu la tient a part du conteneur (objet construit en place : conteneur copie
// dans l'objet, microcode alloue ailleurs) ; 0 : elle suit la partie virtuelle du conteneur.
void OnShaderCreate(uint8_t* base, uint32_t object, uint32_t container, uint32_t physical = 0) {
  if (!object || !container || (RT_LOAD_U32(container) & 0xFFFFFFEE) != 0x102A1100) return;   // bit 4 : informations de debogage (bibliotheque NUI)
  const bool pixel = !(RT_LOAD_U32(container) & 1);
  const uint32_t virtual_size = RT_LOAD_U32(container + 4);
  const uint32_t physical_size = RT_LOAD_U32(container + 8);
  const uint32_t shader = container + RT_LOAD_U32(container + 0x18);
  const uint32_t size = RT_LOAD_U32(shader + 4);
  const uint32_t microcode = (physical ? physical : container + virtual_size) + RT_LOAD_U32(shader);
  // Trials Fusion : des objets `vtpage*` (PS 8C5C8428 / 33753D4E, VS BA49E7AE / FB545783 / 4CE17754) sont crees avant que le jeu ecrive leur
  // microcode : la memoire garde celui d'un ancien occupant (cle differente a chaque lancement, flux de controle qui sort de `size`, mesure
  // en memoire invitee). Pas un shader utilisable : ni cle, ni conteneur, ni dump (? le microcode est ecrit plus tard, non mesure).
  if (!ngpu::MicrocodeCoherent(base + microcode, size / 4)) {
    static std::atomic<int> logged{0};
    if (logged++ < 10) RTLOG_INFO("native_gpu: objet shader {:08X} : pas de microcode coherent en {:08X} ({} instructions), ignore", object, microcode, size / 12);
    std::lock_guard<std::mutex> lock(g_shader_mutex);
    g_objects[object] = {0, physical_size};
    return;
  }
  const uint64_t hash = XXH3_64bits(base + microcode, size);
  // conteneur complet (partie virtuelle puis partie physique) : copie contigue, quelle que soit la disposition en memoire du jeu
  const auto whole = [&] {
    std::vector<uint8_t> out(base + container, base + container + virtual_size);
    const uint8_t* phys = base + (physical ? physical : container + virtual_size);
    out.insert(out.end(), phys, phys + physical_size);
    return out;
  };
  const bool known = Known(hash) || TranslateNow(hash, pixel, whole());   // hors de g_shader_mutex : le fil de rendu le prend
  std::lock_guard<std::mutex> lock(g_shader_mutex);
  g_objects[object] = {known ? hash : 0, physical_size, RT_LOAD_U32(shader), size / 4, ngpu::MicrocodeExportsMemory(base + microcode, size / 4)};
  const bool nui = XdNuiShaderKnown(hash);   // aussi traduit pour les tampons de commandes de la NUI (nui_front.cpp)
  if ((known || nui) && (RT_LOAD_U32(container) & 1)) {
    const uint8_t* bytes = base + microcode;
    g_vs_masked.emplace(MaskedUcodeKey(std::vector<uint8_t>(bytes, bytes + size)), hash);
  }
  if ((known || nui) && !g_containers.count(hash)) g_containers.emplace(hash, whole());
  if (known) return;
  if (g_missing_logged.insert(hash).second) {
    RTLOG_WARN("native_gpu: {} shader {:016X} not in the shader cache (object {:08X}) : draw skipped, microcode written to {}",
                pixel ? "pixel" : "vertex", hash, object, xd_profile::kMissingShaderDir);
    const std::vector<uint8_t> data = whole();
    DumpMissingShader(hash, pixel, data.data(), data.size());
  }
}

// Constructeur d'objet shader appele par le jeu sur un objet qu'il a alloue lui-meme (objet = r3, partie physique = r4) : le
// conteneur y a ete copie plus tot, a un decalage qui depend de la XDK (vertex +872, pixel +40 pour la 2.0.11775) ; on le retrouve par sa
// signature plutot que par un decalage code en dur.
void OnShaderCreateInPlace(uint8_t* base, uint32_t object, uint32_t physical) {
  if (!object || !physical) return;
  for (uint32_t off = 8; off <= 1024; off += 4) {
    if ((RT_LOAD_U32(object + off) & 0xFFFFFFEE) == 0x102A1100) {
      OnShaderCreate(base, object, object + off, physical);
      return;
    }
  }
}

// Partie physique d'un objet shader dont le conteneur est en `object + container_offset`. Le pointeur suit l'en-tete de ressource D3D (24 octets)
// d'un pixel shader et deux mots plus loin celui d'un vertex shader (mesure : XDK 4802, l'autre mot est nul). Lu a +32 pour les deux, un pixel
// shader prenait la memoire voisine pour son microcode : cle fausse, dessin saute, capture inutilisable.
uint32_t ShaderPhysicalPart(uint8_t* base, uint32_t object, uint32_t container_offset) {
  const uint32_t container = object + container_offset;
  const uint32_t shader = container + RT_LOAD_U32(container + 0x18), size = RT_LOAD_U32(shader + 4);
  const bool pixel = !(RT_LOAD_U32(container) & 1);
  const uint32_t vertex_offset = xd_profile::kShader_physical_ptr, pixel_offset = 24;
  uint32_t fallback = 0;
  for (const uint32_t offset : {pixel ? pixel_offset : vertex_offset, pixel ? vertex_offset : pixel_offset}) {
    if (offset >= container_offset) continue;
    const uint32_t physical = RT_LOAD_U32(object + offset);
    if (physical < 0xA0000000u || (physical & 3)) continue;   // vues physiques seulement : un autre champ ne se dereference pas
    if (ngpu::MicrocodeCoherent(base + physical + RT_LOAD_U32(shader), size / 4)) return physical;
    if (!fallback) fallback = physical;
  }
  return fallback;
}

ShaderObject FindShaderObject(uint32_t object) {
  if (!object) return {};
  std::lock_guard<std::mutex> lock(g_shader_mutex);
  auto it = g_objects.find(object);
  return it == g_objects.end() ? ShaderObject{} : it->second;
}

// Etat du peripherique a cet appel (constantes ecrites dans son dos comprises), dans g_cur->state.
void UpdateState(uint8_t* base) {
  xd_front::StatePatch patches[2];   // dans l'ordre de l'etat : sommets, puis pixels
  for (int pixel = 0; pixel < 2; ++pixel) {
    const uint32_t first = g_cur->gpu_first[pixel], last = g_cur->gpu_last[pixel];
    if (first >= last) continue;
    const uint32_t block = pixel ? xenos::device::kPixelConstants : xenos::device::kVertexConstants;
    patches[pixel] = {block + 16 * first, block + 16 * last, g_cur->gpu_constants[pixel] + 16 * first};
  }
  xenos::ForEachCanonicalSegment(Layout(), base + g_cur->device,
                                 [&](uint32_t at, const uint8_t* source, uint32_t size) { g_cur->state.Write(at, source, size, patches); });
}

// Instantane pour un appel enregistre : decalage de sa table dans l'arene de l'image.
size_t SnapshotState(uint8_t* base) {
  UpdateState(base);
  return g_cur->state.Commit(g_cur->recording.arena, g_cur->recording.serial);
}

// Etat contigu d'un instantane de l'enregistrement en cours : le dernier, sinon reconstitue.
xenos::DeviceState RecordedState(size_t snapshot) {
  if (snapshot == g_cur->state.last_table()) return {g_cur->state.last()};
  static StateAssembler assembler;   // sous g_rec_mutex
  assembler = {};
  return {assembler.Load(g_cur->recording.arena, snapshot)};
}

// Predicated tiling: the only tile the current calls are for (SetPredication(D3DPRED_TILE(i)), bits 2i and 2i+1), -1 = all or unknown.
int32_t CurrentTile(uint8_t* base) {
  if (!xd_profile::kTilePredicateOffset) return -1;
  const uint32_t mask = RT_LOAD_U32(g_cur->device + xd_profile::kTilePredicateOffset);
  if (!mask) return -1;
  const int tile = std::countr_zero(mask) / 2;
  return mask & ~(3u << (2 * tile)) ? -1 : tile;
}

bool ReadRect(uint8_t* base, uint32_t address, int32_t rect[4]) {
  if (!address) return false;
  for (int i = 0; i < 4; ++i) rect[i] = int32_t(RT_LOAD_U32(address + 4 * i));
  return true;
}
void ReadColor(uint8_t* base, uint32_t address, float color[4]) {
  for (int c = 0; c < 4 && address; ++c) {
    const uint32_t bits = RT_LOAD_U32(address + 4 * c);
    std::memcpy(&color[c], &bits, 4);
  }
}

// Octets par pixel d'un format de texture Xenos non compresse (0 : autre format, taille inconnue).
uint32_t GuestBytesPerPixel(uint32_t format) {
  switch (format) {
    case 2: case 8: case 9: return 1;                                   // k_8, k_8_A, k_8_B
    case 3: case 4: case 5: case 10: case 15: case 24: case 30: return 2;   // 16 bits
    case 6: case 7: case 14: case 16: case 17: case 22: case 23: case 25: case 31: case 33: case 36: case 50: case 54: case 55: case 56: return 4;
    case 26: case 32: case 34: case 37: return 8;
    case 35: case 38: return 16;
    default: return 0;
  }
}

// ---- relecture d'un Resolve vers la memoire invitee (travail des peripheriques NUI, comme NuiResolved du Dashboard) ----
// La NUI du jeu (suivi du squelette) lit sur le processeur le resultat de ses Resolve, que le GPU de la console ecrit en memoire
// invitee ; ici le rendu est dans une texture hote : elle est relue (soumission + attente) et ecrite a la destination, en pavage
// materiel (32x32) et avec l'endianness de la texture de destination. Refusee (comptee) si l'echelle de rendu n'est pas 1.
std::atomic<uint64_t> g_readbacks{0}, g_readbacks_refused{0};
void ReadBackResolve(const DeferredCall& call, const xenos::DeviceState& state) {
  const uint32_t dest = state.Reg(0x2319) & 0xFFFFF000;   // RB_COPY_DEST_BASE
  const uint32_t pitch = state.Reg(0x231A) & 0x3FFF;      // RB_COPY_DEST_PITCH
  const uint32_t height = (state.Reg(0x231A) >> 16) & 0x3FFF;
  if (!dest || !pitch || !height) return;
  int32_t rect[4] = {0, 0, int32_t(pitch), int32_t(height)};
  if (call.resolve.has_rect) std::copy(call.resolve.rect, call.resolve.rect + 4, rect);
  const uint32_t x0 = uint32_t(call.resolve.has_dest_point ? call.resolve.dest_x : rect[0]);
  const uint32_t y0 = uint32_t(call.resolve.has_dest_point ? call.resolve.dest_y : rect[1]);
  const uint32_t rw = uint32_t(rect[2] - rect[0]), rh = uint32_t(rect[3] - rect[1]);
  std::vector<uint8_t> data;
  uint32_t w = 0, h = 0, bpp = 0;
  plume::RenderFormat fmt = plume::RenderFormat::UNKNOWN;
  float sx = 1, sy = 1;
  if (!g_renderer->ReadResolvedNow(dest, data, w, h, fmt, bpp, sx, sy)) {
    if (++g_readbacks_refused <= 4)
      RTLOG_WARN("native_gpu: NUI resolve to {:08X} not read back (host format {}, scale {})", dest, int(fmt), sx);
    return;
  }
  // L'hote range certains formats sur plus d'octets que le jeu (4 octets -> R16G16B16A16) : ecrits tels quels, ils debordent de la texture sur
  // les allocations voisines (Kinect Adventures! : 640 Kio de trop, tampons de commandes du suivi effaces).
  if (call.resolve_bpp && call.resolve_bpp != bpp) {
    if (++g_readbacks_refused <= 4) RTLOG_WARN("native_gpu: resolve to {:08X} not read back ({} bytes/pixel in the game, {} on the host)", dest, call.resolve_bpp, bpp);
    return;
  }
  uint8_t* mem = g_memory->TranslatePhysical(dest);
  const uint32_t log2bpp = bpp == 1 ? 0 : bpp == 2 ? 1 : bpp == 4 ? 2 : bpp == 8 ? 3 : 4;
  // Surface hote a l'echelle (sx, sy) de la resolution choisie : le jeu relit un echantillon par pixel de la console.
  for (uint32_t row = 0; row < rh; ++row) {
    for (uint32_t col = 0; col < rw; ++col) {
      const uint32_t px = x0 + col, py = y0 + row;
      const uint32_t hx = uint32_t((float(px) + 0.5f) * sx), hy = uint32_t((float(py) + 0.5f) * sy);
      if (hx >= w || hy >= h) continue;
      uint8_t pixel[16];
      std::memcpy(pixel, data.data() + (size_t(hy) * w + hx) * bpp, bpp);
      if (bpp >= 4) xenos::SwapEndian(pixel, bpp, call.resolve_endian);
      else if (bpp == 2 && call.resolve_endian == 1) std::swap(pixel[0], pixel[1]);
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), pitch, log2bpp), pixel, bpp);
    }
  }
  if (++g_readbacks <= (Trace() ? 40u : 1u))
    RTLOG_INFO("native_gpu: resolve read back #{} : {}x{} at {:08X} (point {},{}), {} bytes/pixel, endian {}, lr {:08X}", g_readbacks.load(), rw, rh, dest, x0,
                y0, bpp, call.resolve_endian, call.lr);
}

// ---- chaine de luminance de Trials Fusion : relue par le processeur ----
// L'exposition est calculee par le code du jeu (constante c1.w du composite : monte de 1 par seconde vers une cible quasi infinie quand la
// memoire de destination reste a zero, mesure RADV 19/12) : les petites copies (<= 64x64, k_16_FLOAT / k_16_16_FLOAT / k_16_16 entier
// signe a biais) sont donc ecrites en memoire invitee, comme ReadBackResolve (qui ne sert qu'aux peripheriques NUI).
std::atomic<uint64_t> g_small_readbacks{0};
static float HalfBitsToFloat(uint16_t h) {
  const uint32_t e = (h >> 10) & 31, m = h & 1023;
  const float f = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? 65504.0f : std::ldexp(float(m | 1024), int(e) - 25);
  return (h & 0x8000) ? -f : f;
}
void ReadBackSmallResolve(const DeferredCall& call, const xenos::DeviceState& state) {
  if (call.resolve.flags & 4) return;  // copie de profondeur
  const uint32_t info = state.Reg(0x231B);  // RB_COPY_DEST_INFO
  const uint32_t destFormat = (info >> 7) & 0x3F, numberType = (info >> 13) & 7, endian = info & 7;
  const uint32_t dest = state.Reg(0x2319) & 0xFFFFF000, pitch = state.Reg(0x231A) & 0x3FFF, height = (state.Reg(0x231A) >> 16) & 0x3FFF;
  if (!dest || !pitch || !height || pitch > 64 || height > 64) return;
  const bool fixed = destFormat == 25 && (numberType == 1 || numberType == 3);
  if (destFormat != 30 && destFormat != 31 && !fixed) return;
  std::vector<uint8_t> data;
  uint32_t w = 0, h = 0, bpp = 0;
  plume::RenderFormat fmt = plume::RenderFormat::UNKNOWN;
  float sx = 1, sy = 1;
  const bool read = g_renderer->ReadResolvedNow(dest, data, w, h, fmt, bpp, sx, sy);
  if (static const bool log = std::getenv("XD_PM4_SMALL_READBACK_LOG") != nullptr; log) {   // diagnostic : pourquoi une petite copie n'est (pas) relue
    static int printed = 0;
    if (printed++ < 40) RTLOG_INFO("[smallreadback] dest {:08X} {}x{} format {} lu {} hote {}x{} fmt {} bpp {} echelle {} {}", dest, pitch, height, destFormat, read, w, h, int(fmt), bpp, sx, sy);
  }
  if (!read || fmt != plume::RenderFormat::R16G16_FLOAT || bpp != 4) return;
  const int32_t bias = int32_t(info << 10) >> 26;  // RB_COPY_DEST_INFO COPY_DEST_EXP_BIAS
  uint8_t* mem = g_memory->TranslatePhysical(dest);
  const uint32_t log2bpp = destFormat == 30 ? 1 : 2;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < pitch; ++x) {
      const uint32_t hx = uint32_t((float(x) + 0.5f) * sx), hy = uint32_t((float(y) + 0.5f) * sy);
      if (hx >= w || hy >= h) continue;
      const uint8_t* src = data.data() + (size_t(hy) * w + hx) * 4;
      uint16_t half[2] = {uint16_t(src[0] | src[1] << 8), uint16_t(src[2] | src[3] << 8)};
      uint8_t pixel[4];
      if (fixed) {
        for (int c = 0; c < 2; ++c) {
          const long v = std::lround(HalfBitsToFloat(half[c]) * std::ldexp(1.0f, bias));
          const int16_t raw = int16_t(std::clamp<long>(v, -32768, 32767));
          pixel[2 * c] = uint8_t(raw & 0xFF);
          pixel[2 * c + 1] = uint8_t(uint16_t(raw) >> 8);
        }
      } else {
        std::memcpy(pixel, src, 4);
      }
      const uint32_t bytes = destFormat == 30 ? 2 : 4;
      xenos::SwapEndian(pixel, bytes, endian);
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(x), int32_t(y), pitch, log2bpp), pixel, bytes);
    }
  }
  if (++g_small_readbacks <= 3) RTLOG_INFO("native_gpu: small resolve read back : {}x{} at {:08X}, dest format {}, endian {}, bias {}", pitch, height, dest, destFormat, endian, bias);
}

// ---- petits resolves relus par le processeur : retour en memoire invitee ----
// Trials Fusion (memoire virtuelle de textures) : le moteur rend les demandes de pages dans une cible 8_8_8_8 de 256x128 (shaders vtpagerequest), la copie
// en memoire (k_8_8_8_8, tous les 4 images) et la relit sur le processeur pour choisir les pages a charger (VTLoader / VTDECOMPRESS, fichiers data\vtex).
// Sans retour en memoire invitee, la zone reste a zero : aucune page chargee, caches 4096x4096 DXT5 vides, terrain sans albedo (mesure 19/12 : lectures
// de pages vtex a decalage non nul seulement avec ce retour). Les copies couleur de 65536 texels au plus (XD_PM4_READBACK_MAX, 0 = aucune ; adresses
// seules : XD_PM4_READBACK_DEST=<hex>[,...], sans limite de taille) vers k_8_8_8_8 / k_8, rendues en RGBA8 par l'hote, sont donc ecrites en pavage materiel
// avec le boutisme de RB_COPY_DEST_INFO (k_8 : composante R). Lecture differee (QueueResolvedRead) : une seule attente du GPU en fin d'image.
struct PendingReadback {
  ng::Renderer::QueuedRead read;
  uint32_t dest, dest_format, endian, pitch, height;
  bool swap_rb;      // RB_COPY_DEST_INFO bit 24
  uint32_t region_w, region_h;   // region copiee (fenetre de scissor) si plus petite que pitch x hauteur, sinon 0
  uint64_t serial;   // image de rendu qui a enregistre la copie
  uint32_t number = 0;   // RB_COPY_DEST_INFO.copy_dest_number : 0 fraction non signee (mise a l'echelle), 2 entier non signe (octet repris tel quel)
  bool d3d = false;      // jeu D3D : texels de l'hote deja dans la disposition de la texture (Resolve), seul le boutisme change
  bool superseded = false;   // d3d : une copie de la meme image relit la meme zone apres celle-ci, rien a ecrire
  std::vector<uint8_t> before = {};   // octets invites de la destination a la demande : d3d = surface tuilee (GuestSpan), table de pages = texels en ordre (GuestTexels)
  std::vector<uint32_t> stale_pages = {};   // table de pages : pages ecrites entre l'envoi de la table au GPU et la copie (triees)
};
std::deque<PendingReadback> g_pending_readbacks;   // fil de rendu
ngpu::LateStores g_table_stores;                   // recopies de la table de pages
uint64_t g_readback_serial = 0;

int Rb16Mode();
std::vector<uint8_t> GuestTexels(const PendingReadback& p);

void QueueResolveReadback(const DeferredCall& call, const xenos::DeviceState& state) {
  if (static const bool log = std::getenv("XD_PM4_READBACK_LOG") != nullptr; log) {   // diagnostic : toutes les formes de petits resolves (une ligne par forme)
    static std::set<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>> shapes;
    const uint32_t info = state.Reg(0x231B), pitch = state.Reg(0x231A) & 0x3FFF, height = (state.Reg(0x231A) >> 16) & 0x3FFF;
    if (pitch * height <= 65536 && shapes.emplace(pitch, height, (info >> 7) & 0x3F, (info >> 13) & 7, call.resolve.flags).second)
      RTLOG_INFO("[readback] {}x{} dest {:08X} format {} numtype {} endian {} flags {:X} rect {}", pitch, height, state.Reg(0x2319) & 0xFFFFF000, (info >> 7) & 0x3F, (info >> 13) & 7, info & 7, call.resolve.flags, call.resolve.has_rect);
  }
  if (call.resolve.flags & 4) return;   // copie de profondeur (essai D24S8 dans un 8_8_8_8 le 19/12 : aucun effet sur les pages)
  static const uint32_t max_texels = [] {
    const char* e = std::getenv("XD_PM4_READBACK_MAX");
    return e ? uint32_t(std::strtoul(e, nullptr, 10)) : 65536u;
  }();
  static const std::vector<uint32_t> wanted = [] {
    std::vector<uint32_t> v;
    if (const char* e = std::getenv("XD_PM4_READBACK_DEST"))
      for (const char* p = e; *p;) {
        char* end = nullptr;
        v.push_back(uint32_t(std::strtoul(p, &end, 16)));
        p = *end == ',' ? end + 1 : end;
        if (end == p && *p) break;
      }
    return v;
  }();
  const uint32_t dest = state.Reg(0x2319) & 0xFFFFF000, info = state.Reg(0x231B);
  const uint32_t dest_format = (info >> 7) & 0x3F, pitch = state.Reg(0x231A) & 0x3FFF, height = (state.Reg(0x231A) >> 16) & 0x3FFF;
  // k_1_5_5_5 (table de pages de la memoire virtuelle de Trials Fusion, mises a jour partielles par lecture-modification-ecriture : le jeu relit sa
  // table de la memoire invitee a chaque image) : ecriture en memoire invitee par defaut ; XD_PM4_PAGETABLE=0 la coupe (table vide, sol d'un seul
  // aplat). Mesure 21/12 avec setTexLOD (xenosrecomp 0017) et copy_dest_number 2 : 35968 entrees non nulles sur 4194304 au lieu de 0-19, albedo
  // du terrain visible. Cout : la texture 2048x2048 est renvoyee en entier a chaque image.
  static const bool page_table = [] { const char* e = std::getenv("XD_PM4_PAGETABLE"); return !(e && e[0] == '0'); }();
  if (!dest || !pitch || !height || (dest_format != 6 && dest_format != 2 && dest_format != 30 && !(dest_format == 3 && page_table) && !(dest_format == 25 && Rb16Mode() != 0))) return;
  const uint32_t texels = call.resolve.has_rect ? uint32_t(call.resolve.rect[2] - call.resolve.rect[0]) * uint32_t(call.resolve.rect[3] - call.resolve.rect[1]) : pitch * height;
  if (texels > max_texels && std::find(wanted.begin(), wanted.end(), dest) == wanted.end()) return;
  PendingReadback pending{{}, dest, dest_format, info & 7, pitch, height, bool((info >> 24) & 1),
                           call.resolve.has_rect ? uint32_t(call.resolve.rect[2]) : 0u, call.resolve.has_rect ? uint32_t(call.resolve.rect[3]) : 0u, g_readback_serial, (info >> 13) & 7};
  if (!g_renderer->QueueResolvedRead(dest, pending.read)) return;
  // k_16_FLOAT : luminance adaptee de Trials Fusion, relue par le processeur pour l'exposition du composite (image hote R16G16F, composante R).
  const bool half_pair = pending.read.format == plume::RenderFormat::R16G16_FLOAT;
  if (pending.read.bytes_per_pixel != 4 ||
      (dest_format == 30 ? !half_pair
                         : pending.read.format != plume::RenderFormat::R8G8B8A8_UNORM && !(dest_format == 25 && (half_pair || pending.read.format == plume::RenderFormat::R16G16_UNORM))))
    return;   // tampon deja cree, simplement ignore
  // Table de pages : le GPU la recopie en partant de ce qu'il en a lu a l'envoi de la texture. Memoire relevee AVANT le test du surveillant :
  // une page intacte depuis l'envoi donne ce que le GPU a lu ; une page ecrite depuis n'est pas recopiee (le jeu refait la copie a l'image
  // suivante). XD_PM4_TABLE_MERGE=0 : tout texel recopie, sans condition.
  static const bool merge = [] { const char* e = std::getenv("XD_PM4_TABLE_MERGE"); return !(e && e[0] == '0'); }();
  uint32_t stamp = 0;
  if (dest_format == 3 && merge && g_watcher && g_renderer->IntegerTextureStamp(dest, stamp)) {
    pending.before = GuestTexels(pending);
    const uint32_t rows = pending.region_h ? std::min(pending.region_h, height) : height;
    const uint32_t span = ((pitch + 31) & ~31u) * ((rows + 31) & ~31u) * 2;
    for (uint32_t page = dest; page < dest + span; page += 4096)
      if (g_watcher->Dirty(page, 4096, stamp)) pending.stale_pages.push_back(page);
  }
  g_pending_readbacks.push_back(std::move(pending));
}

// Jeux D3D : une petite copie couleur peut etre lue par le processeur (Trials HD : luminance moyenne 1x1 en k_8_8_8_8, d'ou le jeu tire son
// exposition ; memoire a zero = exposition au maximum, image brulee). RB_COPY_DEST_INFO y est nul : format et boutisme viennent de la texture.
// XD_D3D_READBACK_MAX : nombre de texels au plus (65536 ; 0 = aucune copie). Crackdown calcule son exposition sur une copie 320x180
// (`sub_825AA008`) : non recopiee, elle reste noire et l'image est brulee.
bool SameTexels(uint32_t guest_format, plume::RenderFormat host) {
  using F = plume::RenderFormat;
  switch (guest_format) {
    case 2: return host == F::R8_UNORM;
    case 6: return host == F::R8G8B8A8_UNORM;
    case 30: return host == F::R16_FLOAT;
    case 31: return host == F::R16G16_FLOAT;
    case 32: return host == F::R16G16B16A16_FLOAT;
    case 36: return host == F::R32_FLOAT;
    default: return false;
  }
}
// Octets que la recopie de `p` remplacera. La recopie a une image de retard : si le jeu les a changes entre-temps, la zone est a lui (reecrite
// ou reattribuee). Compares eux-memes : le surveillant d'ecritures travaille par page, un voisin suffirait a annuler la recopie.
std::vector<uint8_t> GuestTexels(const PendingReadback& p) {
  const uint32_t bpp = p.dest_format == 3 ? 2 : p.read.bytes_per_pixel, scale_x = uint32_t(p.read.scale_x + 0.5f), scale_y = uint32_t(p.read.scale_y + 0.5f);
  const uint32_t limit_x = p.region_w ? std::min(p.region_w, p.pitch) : p.pitch, limit_y = p.region_h ? std::min(p.region_h, p.height) : p.height;
  const uint8_t* mem = g_memory->TranslatePhysical(p.dest);
  const uint32_t cols = std::min(limit_x, scale_x ? (p.read.width + scale_x - 1) / scale_x : limit_x);
  const uint32_t rows = std::min(limit_y, scale_y ? (p.read.height + scale_y - 1) / scale_y : limit_y);
  std::vector<uint8_t> out(size_t(cols) * rows * bpp);
  for (uint32_t y = 0; y < rows; ++y)
    ngpu::ForTiledRow(cols, y, p.pitch, uint32_t(std::countr_zero(bpp)), [&](uint32_t offset, uint32_t x, uint32_t n) {
      std::memcpy(&out[(size_t(y) * cols + x) * bpp], mem + offset, size_t(n) * bpp);
    });
  return out;
}

// Jeux D3D : texels de la destination que la recopie de `p` remplacera, et octets de la surface tuilee qui les portent (calcules une fois par
// forme). Releve et compare en bloc : texel par texel, une 320x180 coutait 16 % d'un coeur a Crackdown (30 -> 26 img/s).
struct ReadbackShape { uint32_t cx, cy, bpp; size_t span; };
ReadbackShape ShapeOf(const PendingReadback& p) {
  const uint32_t scale_x = uint32_t(p.read.scale_x + 0.5f), scale_y = uint32_t(p.read.scale_y + 0.5f);
  uint32_t cx = std::min(p.region_w, p.pitch), cy = std::min(p.region_h, p.height);
  if (scale_x) cx = std::min(cx, (p.read.width + scale_x - 1) / scale_x);
  if (scale_y) cy = std::min(cy, (p.read.height + scale_y - 1) / scale_y);
  ReadbackShape shape{cx, cy, p.read.bytes_per_pixel, 0};
  static std::map<std::array<uint32_t, 4>, size_t> spans;   // fil de rendu
  size_t& span = spans[{cx, cy, p.pitch, shape.bpp}];
  if (!span)
    for (uint32_t y = 0; y < cy; ++y)
      for (uint32_t x = 0; x < cx; ++x)
        span = std::max(span, size_t(xenos::TiledOffset2D(int32_t(x), int32_t(y), p.pitch, uint32_t(std::countr_zero(shape.bpp)))) + shape.bpp);
  shape.span = span;
  return shape;
}
std::vector<uint8_t> GuestSpan(const PendingReadback& p) {
  const uint8_t* mem = g_memory->TranslatePhysical(p.dest);
  return std::vector<uint8_t>(mem, mem + ShapeOf(p).span);
}
// Les texels de la zone sont-ils ceux du releve ? Un voisin ecrit dans la meme etendue ne compte pas : verification texel par texel alors.
bool Unchanged(const PendingReadback& p) {
  const ReadbackShape shape = ShapeOf(p);
  const uint8_t* mem = g_memory->TranslatePhysical(p.dest);
  if (p.before.size() != shape.span) return false;
  if (std::memcmp(mem, p.before.data(), shape.span) == 0) return true;
  for (uint32_t y = 0; y < shape.cy; ++y)
    for (uint32_t x = 0; x < shape.cx; ++x) {
      const uint32_t at = xenos::TiledOffset2D(int32_t(x), int32_t(y), p.pitch, uint32_t(std::countr_zero(shape.bpp)));
      if (std::memcmp(mem + at, p.before.data() + at, shape.bpp) != 0) return false;
    }
  return true;
}

void QueueD3dReadback(const DeferredCall& call, const xenos::DeviceState& state) {
  static const uint32_t max_texels = [] {
    const char* e = std::getenv("XD_D3D_READBACK_MAX");
    return e ? uint32_t(std::strtoul(e, nullptr, 10)) : 65536u;
  }();
  const ng::ResolveCall& resolve = call.resolve;
  if ((resolve.flags & 4) || !resolve.dest_format || resolve.dest_slice) return;  // a 3D slice is tiled with its neighbours
  const uint32_t dest = state.Reg(0x2319) & 0xFFFFF000, pitch = state.Reg(0x231A) & 0x3FFF, height = (state.Reg(0x231A) >> 16) & 0x3FFF;
  if (!dest || !pitch || !height || uint64_t(pitch) * height > max_texels) return;   // toute la texture est relue
  const uint32_t w = resolve.has_rect ? uint32_t(resolve.rect[2] - resolve.rect[0]) : pitch, h = resolve.has_rect ? uint32_t(resolve.rect[3] - resolve.rect[1]) : height;
  const uint32_t x0 = uint32_t(resolve.has_dest_point ? resolve.dest_x : resolve.has_rect ? resolve.rect[0] : 0);
  const uint32_t y0 = uint32_t(resolve.has_dest_point ? resolve.dest_y : resolve.has_rect ? resolve.rect[1] : 0);
  PendingReadback pending{{}, dest, resolve.dest_format, call.resolve_endian, pitch, height, false, x0 + w, y0 + h, g_readback_serial, 0, true};
  if (!g_renderer->QueueResolvedRead(dest, pending.read) || !SameTexels(resolve.dest_format, pending.read.format)) return;
  // La relecture porte sur toute la texture : elle couvre les copies de cette image vers une zone contenue dans la sienne (Crackdown : 14 par
  // image vers la meme 128x128). A zone egale, le releve « avant » est repris.
  for (auto q = g_pending_readbacks.rbegin(); q != g_pending_readbacks.rend() && q->serial == g_readback_serial; ++q) {
    if (!q->d3d || q->superseded || q->dest != dest || q->dest_format != pending.dest_format || q->endian != pending.endian || q->pitch != pitch ||
        q->height != height || q->region_w > pending.region_w || q->region_h > pending.region_h)
      continue;
    q->superseded = true;
    if (q->region_w == pending.region_w && q->region_h == pending.region_h) pending.before = std::move(q->before);
  }
  if (pending.before.empty()) pending.before = GuestSpan(pending);
  g_pending_readbacks.push_back(std::move(pending));
}

// Appelee apres EndFrame de l'image `g_readback_serial` : EndFrame attend alors l'image precedente (deux images en vol), donc les copies des images
// anterieures sont terminees ; celles de l'image courante sont ecrites a l'appel suivant (le GPU de la console a, lui aussi, une image de retard).
// XD_READTRACE=1 (diagnostic, pile guest du premier lecteur) : apres chaque recopie d'une petite resolution en memoire invitee, ses pages sont protegees (PROT_NONE, 3 vues
// A/C/E) ; la premiere lecture du processeur invite journalise la pile `sub_...` (fil, adresse) et rend l'acces. Un seul declencheur par plage.
struct ReadTrap { uint8_t* lo[3]; size_t len; uint32_t phys; };
ReadTrap g_trap{};
std::atomic<int> g_trap_armed{0}, g_trap_logs{0};
struct sigaction g_trap_old;
// XD_READTRACE=2 : meme principe pour TOUTES les resolutions (profondeur comprise, jamais recopiees en memoire invitee) : 64 plages au plus,
// une par adresse de destination ; un acces du processeur invite (lecture ou ecriture) journalise la forme de la resolution et la pile.
struct MultiTrap { uint8_t* lo[3]; size_t len; uint32_t phys; char tag[40]; std::atomic<int> armed; };
MultiTrap g_multi[64];
std::atomic<int> g_multi_count{0};
void TrapHandler(int sig, siginfo_t* info, void* ctx) {
  uint8_t* a = static_cast<uint8_t*>(info->si_addr);
  for (int i = 0, n = g_multi_count.load(); i < n; ++i) {
    MultiTrap& t = g_multi[i];
    if (!t.armed.load()) continue;
    for (int v = 0; v < 3; ++v)
      if (a >= t.lo[v] && a < t.lo[v] + t.len) {
        for (int w = 0; w < 3; ++w) mprotect(t.lo[w], t.len, PROT_READ | PROT_WRITE);
        t.armed = 0;
        if (std::this_thread::get_id() != g_render_tid.load()) {
          void* frames[24];
          const int depth = backtrace(frames, 24);
          char** names = backtrace_symbols(frames, depth);
          std::string stack;
          for (int k = 0; k < depth; ++k) {
            const char* nm = names ? names[k] : "?";
            if (const char* f = std::strstr(nm, "sub_")) stack += std::string(" ") + std::string(f, std::strcspn(f, ") "));
          }
          const bool write = static_cast<ucontext_t*>(ctx)->uc_mcontext.gregs[REG_ERR] & 2;
          RTLOG_INFO("[readtrace2] {} de {:08X}+{:X} ({}) fil {}{}", write ? "ECRITURE" : "lecture", t.phys, uint32_t(a - t.lo[v]), t.tag, long(syscall(SYS_gettid)), stack);
          free(names);
        }
        return;
      }
  }
  if (g_trap_armed.load()) {
    for (int v = 0; v < 3; ++v)
      if (a >= g_trap.lo[v] && a < g_trap.lo[v] + g_trap.len) {
        for (int w = 0; w < 3; ++w) mprotect(g_trap.lo[w], g_trap.len, PROT_READ | PROT_WRITE);
        g_trap_armed = 0;
        if (std::this_thread::get_id() != g_render_tid.load() && g_trap_logs++ < 40) {
          void* frames[24];
          const int depth = backtrace(frames, 24);
          char** names = backtrace_symbols(frames, depth);
          std::string stack;
          for (int i = 0; i < depth; ++i) {
            const char* n = names ? names[i] : "?";
            if (const char* f = std::strstr(n, "sub_")) stack += std::string(" ") + std::string(f, std::strcspn(f, ") "));
          }
          RTLOG_INFO("[readtrace] lecture de {:08X}+{:X} (vue {}) fil {}{}", g_trap.phys, uint32_t(a - g_trap.lo[v]), v, long(syscall(SYS_gettid)), stack);
          free(names);
        }
        return;
      }
  }
  if (g_trap_old.sa_flags & SA_SIGINFO) g_trap_old.sa_sigaction(sig, info, ctx);
  else if (g_trap_old.sa_handler != SIG_DFL && g_trap_old.sa_handler != SIG_IGN) g_trap_old.sa_handler(sig);
  else { signal(sig, SIG_DFL); }
}
void ReadTrapDisarm() {
  if (!g_trap_armed.exchange(0)) return;
  for (int w = 0; w < 3; ++w) mprotect(g_trap.lo[w], g_trap.len, PROT_READ | PROT_WRITE);
}
bool ReadTrapInstall() {
  static const char mode = [] {
    const char* e = std::getenv("XD_READTRACE");
    if (!e || (e[0] != '1' && e[0] != '2')) return '0';
    struct sigaction sa{};
    sa.sa_sigaction = TrapHandler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, &g_trap_old);
    return e[0];
  }();
  return mode != '0';
}
void ReadTrapArmAny(uint32_t phys, uint32_t bytes, const std::string& tag) {
  static const bool on = [] { const char* e = std::getenv("XD_READTRACE"); return e && e[0] == '2' && ReadTrapInstall(); }();
  if (!on) return;
  static std::set<uint32_t> seen;
  const int n = g_multi_count.load();
  if (n >= 64 || !seen.insert(phys).second) return;
  MultiTrap& t = g_multi[n];
  const uint32_t first = phys & ~0xFFFu, last = (phys + bytes + 0xFFF) & ~0xFFFu;
  t.phys = phys;
  t.len = last - first;
  std::snprintf(t.tag, sizeof(t.tag), "%s", tag.c_str());
  const uint32_t bases[3] = {0xA0000000u, 0xC0000000u, 0xE0000000u};
  for (int v = 0; v < 3; ++v) t.lo[v] = g_memory->TranslateVirtual<uint8_t*>(bases[v] + first);
  t.armed = 1;
  g_multi_count = n + 1;
  for (int w = 0; w < 3; ++w) mprotect(t.lo[w], t.len, PROT_NONE);
}
void ReadTrapArm(uint32_t phys, uint32_t bytes) {
  static const bool on = [] { const char* e = std::getenv("XD_READTRACE"); return e && e[0] == '1' && ReadTrapInstall(); }();
  if (!on || g_trap_armed.load() || g_trap_logs.load() >= 40) return;
  const uint32_t first = phys & ~0xFFFu, last = (phys + bytes + 0xFFF) & ~0xFFFu;
  g_trap.phys = phys;
  g_trap.len = last - first;
  const uint32_t bases[3] = {0xA0000000u, 0xC0000000u, 0xE0000000u};
  for (int v = 0; v < 3; ++v) g_trap.lo[v] = g_memory->TranslateVirtual<uint8_t*>(bases[v] + first);
  g_trap_armed = 1;
  for (int w = 0; w < 3; ++w) mprotect(g_trap.lo[w], g_trap.len, PROT_NONE);
}

// XD_PM4_RB16 : ecriture en memoire invitee des resolutions k_16_16 petites (pyramide d'occlusion de Trials Fusion lue par `Visibility Culler`,
// `sub_82818D60`). 0 = coupe, 1-4 = essais de conversion, 3 = valeur*1024 entier signe 16 bits, 5 (defaut) = 3 + G := R quand G = 0.
int Rb16Mode() {
  static const int mode = [] { const char* e = std::getenv("XD_PM4_RB16"); return e ? atoi(e) : 5; }();
  return mode;
}

// Une rangee de la copie vers k_1_5_5_5, dans le boutisme de la destination (sur 16 bits, seul l'endian 1 echange). Ecrite pour etre
// vectorisee : la table de pages et les copies relues coutaient un cinquieme du fil de rendu (Trials Evolution).
template <bool kInteger, bool kSwap>
void Row1555(uint8_t* out, const uint8_t* row, uint32_t cols, uint32_t step, int red_shift) {
  for (uint32_t x = 0; x < cols; ++x) {
    uint32_t texel;
    std::memcpy(&texel, row + size_t(x) * step * 4, 4);
    const auto q5 = [](uint32_t v) { return kInteger ? std::min(v, 31u) : (v * 31u + 127u) / 255u; };
    const bool alpha = kInteger ? (texel >> 24) != 0 : (texel >> 24) >= 128;
    uint16_t bits = uint16_t((alpha ? 0x8000u : 0u) | q5((texel >> red_shift) & 255) << 10 | q5((texel >> 8) & 255) << 5 |
                             q5((texel >> (16 - red_shift)) & 255));
    if (kSwap) bits = __builtin_bswap16(bits);
    std::memcpy(out + size_t(x) * 2, &bits, 2);
  }
}

// Rangee de texels de `bpp` octets, un sur `step`.
void GatherRow(uint8_t* out, const uint8_t* row, uint32_t cols, uint32_t step, uint32_t bpp) {
  if (step == 1) std::memcpy(out, row, size_t(cols) * bpp);
  else if (bpp == 4) for (uint32_t x = 0; x < cols; ++x) std::memcpy(out + size_t(x) * 4, row + size_t(x) * step * 4, 4);
  else for (uint32_t x = 0; x < cols; ++x) std::memcpy(out + size_t(x) * bpp, row + size_t(x) * step * bpp, bpp);
}

void FlushResolveReadbacks() {
  static std::atomic<uint64_t> logged{0};
  while (!g_pending_readbacks.empty() && g_pending_readbacks.front().serial < g_readback_serial) {
    PendingReadback& p = g_pending_readbacks.front();
    std::vector<PendingReadback*> later;   // copies suivantes vers la meme destination, encore intactes : notre ecriture n'est pas celle du jeu
    if (p.superseded) {
      g_renderer->RecycleRead(p.read);
      g_pending_readbacks.pop_front();
      continue;
    }
    if (p.d3d) {
      if (!Unchanged(p)) {
        static std::atomic<uint64_t> skipped{0};
        if (const uint64_t n = ++skipped; n <= 4 || n % 1000 == 0)
          RTLOG_INFO("native_gpu: resolve {:08X} {}x{} format {} non recopie : le jeu a ecrit la zone depuis ({} fois)", p.dest, p.pitch, p.height, p.dest_format, n);
        g_renderer->RecycleRead(p.read);
        g_pending_readbacks.pop_front();
        continue;
      }
      for (size_t i = 1; i < g_pending_readbacks.size(); ++i)
        if (PendingReadback& q = g_pending_readbacks[i]; q.d3d && !q.superseded && q.dest == p.dest && Unchanged(q)) later.push_back(&q);
    }
    const uint8_t* data = static_cast<const uint8_t*>(p.read.buffer->map());
    uint8_t* mem = g_memory->TranslatePhysical(p.dest);
    ReadTrapDisarm();
    const uint32_t scale_x = uint32_t(p.read.scale_x + 0.5f), scale_y = uint32_t(p.read.scale_y + 0.5f), w = p.read.width, h = p.read.height;
    uint32_t written_lo = ~0u, written_hi = 0;   // octets ecrits (k_1_5_5_5) : signales au surveillant, la texture qui les lit est a renvoyer
    std::set<uint32_t> written_pages;            // et, table de pages : seulement les pages ou un texel change
    uint32_t kept = 0;   // texels que le processeur a ecrits entre-temps
    const uint32_t limit_x = p.region_w ? std::min(p.region_w, p.pitch) : p.pitch, limit_y = p.region_h ? std::min(p.region_h, p.height) : p.height;
    // Rangee par rangee : les texels sont convertis dans `line` (ordre lineaire), puis ecrits par plages pavees contigues.
    const uint32_t cols = std::min(limit_x, scale_x ? (w + scale_x - 1) / scale_x : limit_x);
    const uint32_t rows = std::min(limit_y, scale_y ? (h + scale_y - 1) / scale_y : limit_y);
    const uint32_t src_bpp = p.d3d ? p.read.bytes_per_pixel : 4;
    const uint32_t out_bpp = p.d3d ? p.read.bytes_per_pixel : p.dest_format == 2 ? 1 : p.dest_format == 3 || p.dest_format == 30 ? 2 : 4;
    const uint32_t out_log2 = uint32_t(std::countr_zero(out_bpp));
    static std::vector<uint8_t> line;   // fil de rendu
    line.resize(size_t(cols) * out_bpp);
    static const bool noInt = std::getenv("XD_PM4_TABLE_NOINT") != nullptr, tableLog = std::getenv("XD_PM4_TABLELOG") != nullptr;
    const int rb16 = Rb16Mode();
    for (uint32_t y = 0; y < rows; ++y) {
      const uint8_t* row = data + size_t(y * scale_y) * w * src_bpp;
      if (p.d3d) {
        GatherRow(line.data(), row, cols, scale_x, out_bpp);   // src_bpp == out_bpp
        // Un texel de 2 octets : seul l'endian 1 l'echange (une rangee entiere en endian 2 ou 3 echangerait des voisins).
        if (out_bpp >= 4 || (out_bpp == 2 && p.endian == 1)) xenos::SwapEndian(line.data(), line.size(), p.endian);
      } else if (p.dest_format == 25) {   // k_16_16 : tampon d'occlusion de Trials Fusion lu par le processeur (essai de conversion XD_PM4_RB16)
        static std::atomic<int> stat_logs{0}, stat_calls{0};
        if (y == 0 && ((stat_logs < 6) || (p.pitch == 256 && ++stat_calls % 150 == 0 && stat_logs < 40))) {
          ++stat_logs;
          uint32_t rmin = 65535, rmax = 0, gmin = 65535, gmax = 0, n = 0;
          double rsum = 0, gsum = 0;
          for (uint32_t yy = 0; yy < p.height && yy * scale_y < h; ++yy)
            for (uint32_t xx = 0; xx < p.pitch && xx * scale_x < w; ++xx) {
              uint16_t r2[2]; std::memcpy(r2, data + (size_t(yy * scale_y) * w + xx * scale_x) * 4, 4);
              rmin = std::min<uint32_t>(rmin, r2[0]); rmax = std::max<uint32_t>(rmax, r2[0]); rsum += r2[0];
              gmin = std::min<uint32_t>(gmin, r2[1]); gmax = std::max<uint32_t>(gmax, r2[1]); gsum += r2[1]; ++n;
            }
          RTLOG_INFO("[rb16] dest {:08X} {}x{} format hote {} R {}..{} moy {:.0f} G {}..{} moy {:.0f} (mode {})", p.dest, p.pitch, p.height, int(p.read.format), rmin, rmax, n ? rsum / n : 0.0, gmin, gmax, n ? gsum / n : 0.0, rb16);
        }
        if (rb16 == 0) continue;
        for (uint32_t x = 0; x < cols; ++x) {
          uint16_t raw[2];
          std::memcpy(raw, row + size_t(x * scale_x) * 4, 4);
          int16_t out[2];
          for (int c = 0; c < 2; ++c) {
            float v;
            if (p.read.format == plume::RenderFormat::R16G16_UNORM) v = raw[c] / 65535.0f;
            else v = HalfBitsToFloat(raw[c]);
            switch (rb16) {
              case 1: out[c] = int16_t(std::lround(std::clamp(v / 32.0f, -1.0f, 1.0f) * 32767.0f)); break;
              case 2: out[c] = int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); break;
              case 3:
              case 5: out[c] = int16_t(std::lround(std::clamp(v * 1024.0f, -32768.0f, 32767.0f))); break;
              default: out[c] = int16_t(raw[c]); break;
            }
          }
          if (rb16 == 5 && out[1] == 0) out[1] = out[0];   // le test d'occlusion du jeu lit le 2e demi-mot (G) : a 0 = « tout au plan proche » = tout occulte
          std::memcpy(&line[size_t(x) * 4], out, 4);
          xenos::SwapEndian(&line[size_t(x) * 4], 4, p.endian);
        }
      } else if (p.dest_format == 30) {   // k_16_FLOAT
        for (uint32_t x = 0; x < cols; ++x) std::memcpy(&line[size_t(x) * 2], row + size_t(x * scale_x) * 4, 2);
        if (p.endian == 1) xenos::SwapEndian(line.data(), line.size(), 1);
      } else if (p.dest_format == 3) {   // k_1_5_5_5 (table de pages de Trials Fusion) : hote RGBA8 mode 3 du shader de resolution = (B, G, R, A) ; l'echange R/B de la copie est deja fait
        // copy_dest_number 2 (entier non signe) : l'octet de la cible 8_8_8_8 est la valeur du champ (saturee a 31, alpha a 1), pas une fraction.
        // La table de pages de Trials Fusion se met a jour en lecture-modification-ecriture : le shader recopie les champs bruts 0..31 de la
        // table, valeur * 1/255 (PS 6398EA62924808FA, c255.x = 0x3B808081) ; la mise a l'echelle * 31 / 255 les ecrasait vers 0 (1..8 -> 0 ou 1).
        const bool integer = p.number == 2 && !noInt;
        const int red_shift = p.swap_rb ? 0 : 16;
        const auto convert = p.endian == 1 ? (integer ? &Row1555<true, true> : &Row1555<false, true>)
                                           : (integer ? &Row1555<true, false> : &Row1555<false, false>);
        convert(line.data(), row, cols, scale_x, red_shift);
        for (uint32_t x = 0; tableLog && x < cols; ++x) {
          const uint8_t* src = row + size_t(x * scale_x) * 4;
          if (!(src[0] | src[1] | src[2])) continue;
          static std::atomic<int> lines{0}, lines_g{0};
          if (src[1] ? lines_g++ < 40 : lines++ < 20)
            RTLOG_INFO("[pagetable] texel ({},{}) octets {} {} {} {} -> {:02X}{:02X} (nombre {}, entier {})", x, y, src[0], src[1], src[2], src[3], line[x * 2], line[x * 2 + 1], p.number, integer ? 1 : 0);
        }
      } else if (p.dest_format == 2) {
        for (uint32_t x = 0; x < cols; ++x) line[x] = row[size_t(x * scale_x) * 4];
      } else {
        GatherRow(line.data(), row, cols, scale_x, 4);
        xenos::SwapEndian(line.data(), line.size(), p.endian);
      }
      if (p.dest_format == 3 && !p.d3d && !p.before.empty()) {
        // `before` en ordre (GuestTexels, memes rangees et colonnes) : une rangee que le GPU a recopiee telle quelle ne change rien.
        const uint8_t* before = &p.before[size_t(y) * cols * 2];
        if (!std::memcmp(line.data(), before, line.size())) continue;
        ngpu::ForTiledRow(cols, y, p.pitch, 1, [&](uint32_t offset, uint32_t x, uint32_t n) {
          if (!std::memcmp(&line[size_t(x) * 2], before + size_t(x) * 2, size_t(n) * 2)) return;
          for (uint32_t i = 0; i < n; ++i) {
            const uint32_t at = offset + 2 * i, page = (p.dest + at) & ~4095u;
            if (std::binary_search(p.stale_pages.begin(), p.stale_pages.end(), page)) continue;
            uint16_t old, value;
            std::memcpy(&old, before + size_t(x + i) * 2, 2);
            std::memcpy(&value, &line[size_t(x + i) * 2], 2);
            if (g_table_stores.Store(mem + at, p.dest + at, old, value)) written_pages.insert(page);
            else kept += std::memcmp(mem + at, &value, 2) != 0;
          }
        });
        continue;
      }
      ngpu::ForTiledRow(cols, y, p.pitch, out_log2, [&](uint32_t offset, uint32_t x, uint32_t n) {
        std::memcpy(mem + offset, &line[size_t(x) * out_bpp], size_t(n) * out_bpp);
        if (p.dest_format == 3 && !p.d3d) {
          written_lo = std::min(written_lo, offset);
          written_hi = std::max(written_hi, offset + n * 2);
        }
      });
    }
    p.read.buffer->unmap();
    for (PendingReadback* q : later) q->before = GuestSpan(*q);
    if (written_hi > written_lo) HostWrote(p.dest + written_lo, written_hi - written_lo);
    for (const uint32_t page : written_pages) HostWrote(page, 4096);
    if (p.dest_format == 3) {
      static std::atomic<uint64_t> table_writes{0};
      static const bool trace_table = std::getenv("XD_PM4_TABLELOG") != nullptr;   // diagnostic : copies k_1_5_5_5 ecrites en memoire invitee
      if (trace_table && ++table_writes <= 300) RTLOG_INFO("[pagetable] copie {:08X} pitch {} region {}x{} octets {:X}..{:X} image {} ; {} pages changees, {} pages ecrites avant la copie, {} texels gardes au processeur", p.dest, p.pitch, p.region_w, p.region_h, written_lo, written_hi, p.serial, written_pages.size(), p.stale_pages.size(), kept);
      else if (!trace_table) ++table_writes;
    }
    if (!p.d3d && p.dest_format != 2 && p.pitch == 256 && p.height == 128) ReadTrapArm(p.dest, p.pitch * p.height * 4);
    if (++logged <= 4) RTLOG_INFO("native_gpu: resolve {:08X} {}x{} format {} relu et ecrit en memoire invitee (hote {}x{})", p.dest, p.pitch, p.height, p.dest_format, p.read.width, p.read.height);
    g_renderer->RecycleRead(p.read);
    g_pending_readbacks.pop_front();
  }
  g_table_stores.NextFrame();
}

// ---- export memoire (memexport) d'un dessin PM4 ----
// Un shader qui ecrit dans eM (XenosRecomp XENOS_NGPU_EXT) range ses elements a l'adresse du flux (constante VS/PS : x = 0x40000000 | adresse >> 2,
// y/z/w = 2^23 + index / format / compte) ; les COHER_DEST_BASE_0..7 (0x2006-0x200D) nomment les fenetres d'export (4 Mio chacune, ngpu_core).
// Trials Fusion : les pages de la memoire virtuelle de textures (caches 4096x4096 DXT5 1BF2E000 / 1CF2E000) sont compressees par un pixel shader
// (VS 0B97B324A220D326, PS C81A62EB) qui exporte les blocs DXT : sans export la memoire reste a zero et le terrain sans albedo.
// Apres le dessin, GPU attendu et plages des flux recopiees en memoire invitee (comme Pm4Reg de native_gpu). DASH_NGPU_PM4EXPORT=0 : desactive.
struct ExportStream {
  uint32_t start, end;
  bool operator==(const ExportStream&) const = default;
};
std::vector<ExportStream> ExportStreams(const xenos::DeviceState& state) {
  std::vector<ExportStream> out;
  for (uint32_t bank : {xenos::device::kVertexConstants, xenos::device::kPixelConstants})
    for (uint32_t c = 0; c < 256; ++c) {
      const uint8_t* k = state.data + bank + 16 * c;
      const uint32_t sx = ngpu::Be32(k), sy = ngpu::Be32(k + 4), sz = ngpu::Be32(k + 8), sw = ngpu::Be32(k + 12);
      if ((sx >> 30) != 1 || (sy >> 23) != 0x96 || (sz >> 23) != 0x96 || (sw >> 23) != 0x96) continue;
      uint32_t log2 = 2;
      switch ((sz >> 8) & 63) {
        case 2: case 8: case 9: log2 = 0; break;
        case 3: case 4: case 5: case 10: case 15: case 24: case 30: log2 = 1; break;
        case 26: case 32: case 37: log2 = 3; break;
        case 38: log2 = 4; break;
        default: break;
      }
      const uint32_t base = (sx << 2) & 0x1FFFFFFF, index = sy & 0x7FFFFF, count = sw & 0x7FFFFF;
      const uint64_t first = uint64_t(base) + (uint64_t(index) << log2);
      const uint64_t end = std::min<uint64_t>(uint64_t(base) + (uint64_t(count) << log2), 0x20000000u);
      static std::atomic<int> shown{0};
      if (shown++ < 12) RTLOG_INFO("native_gpu pm4: flux d'export base {:08X} index {} compte {} format {} (c{})", base, index, count, (sz >> 8) & 63, c);
      if (first < end) out.push_back({uint32_t(first), uint32_t(end)});
    }
  return out;
}

bool ExportsEnabled() {
  static const bool on = [] { const char* e = std::getenv("DASH_NGPU_PM4EXPORT"); return !e || e[0] != '0'; }();
  return on;
}

// Pages de 4 Kio d'un flux.
std::pair<uint32_t, uint32_t> Pages(const ExportStream& st) { return {st.start & ~0xFFFu, (st.end + 0xFFFu) & ~0xFFFu}; }

// Exports par pages : une fenetre n'est reremplie que la ou la memoire invitee a change, et seules les pages ecrites par le GPU sont recopiees. Les
// flux couvrent jusqu'a 16 Mio (cache de sommets decompresses de Trials Evolution) pour quelques Kio ecrits par dessin : tout recopier et tout
// comparer a chaque dessin prenait 60 % du fil de rendu. DASH_NGPU_EXPORT_FULL=1 : tout, a chaque dessin (ancien comportement).
bool ExportByPages() {
  static const bool on = [] { const char* e = std::getenv("DASH_NGPU_EXPORT_FULL"); return !e || e[0] != '1'; }();
  return on && g_watcher;
}
// Par fenetre (adresse de base) : cachet de la derniere copie memoire invitee -> fenetre de chaque page, 0 = jamais.
std::unordered_map<uint32_t, std::vector<uint32_t>> g_window_stamps;   // fil de rendu

void FillExportWindow(uint8_t* window, uint32_t window_base, uint32_t from, uint32_t to, std::vector<uint32_t>& stamps) {
  const auto current = [&](uint32_t page) {
    const uint32_t stamp = stamps[(page - window_base) >> 12];
    return stamp && !g_watcher->Changed(page, stamp);
  };
  for (uint32_t page = from; page < to;) {
    if (current(page)) {
      page += 4096;
      continue;
    }
    uint32_t end = page + 4096;
    while (end < to && !current(end)) end += 4096;
    const uint32_t stamp = g_watcher->Watch(page, end - page);   // avant la lecture : une ecriture pendant la copie la refera
    std::memcpy(window + (page - window_base), g_memory->TranslatePhysical(page), end - page);
    for (; page < end; page += 4096) stamps[(page - window_base) >> 12] = stamp;
  }
}

// `refresh` faux : les fenetres tiennent deja la memoire invitee d'avant la suite de dessins en cours (meme flux). `before` (recopie
// differee) : recoit les pages des flux, bout a bout, telles que les fenetres les tiennent.
void ExportBefore(const xenos::DeviceState& state, const std::vector<ExportStream>& streams, bool refresh, std::vector<uint8_t>* before) {
  if (streams.empty()) return;
  if (before && refresh) {
    before->clear();
    for (const ExportStream& st : streams) {
      const auto [from, to] = Pages(st);
      const uint8_t* guest = g_memory->TranslatePhysical(from);
      before->insert(before->end(), guest, guest + (to - from));
    }
  }
  // Fenetres de 4 Mio de chaque COHER_DEST_BASE jusqu'a la fin des flux (au plus 4 fenetres). Seules les pages des flux sont relues depuis la memoire
  // invitee a chaque dessin (le processeur y ecrit aussi : pages decompressees) : ExportAfter ne regarde qu'elles, et des dizaines de dessins par
  // image (simulation de particules) ne peuvent pas recopier 4 Mio chacun.
  bool based = false;
  for (uint32_t r = 0x2006; r <= 0x200D; ++r) {
    const uint32_t b = state.Reg(r) & 0x1FFFFFFF;
    if (!b) continue;
    uint32_t last = b;
    for (const ExportStream& st : streams)
      if (st.end > b && st.start < b + 4 * ng::Renderer::kExportWindowSize) last = std::max(last, std::min<uint32_t>(st.end, b + 4 * ng::Renderer::kExportWindowSize));
    if (last == b) continue;   // aucun flux ne touche cette base (registre ancien)
    based = true;
    for (uint32_t w = b; w < last; w += ng::Renderer::kExportWindowSize) {
      bool fresh = false;
      uint8_t* window = g_renderer->ExportWindow(w, fresh);
      if (!window) continue;
      std::vector<uint32_t>* stamps = nullptr;
      if (before || !ExportByPages()) {
        if (!g_window_stamps.empty()) g_window_stamps.erase(w);
      } else {
        stamps = &g_window_stamps[w];
        if (fresh || stamps->empty()) stamps->assign(ng::Renderer::kExportWindowPages, 0);
      }
      if (!refresh && !fresh) continue;
      const uint32_t window_end = std::min<uint32_t>(w + ng::Renderer::kExportWindowSize, 0x20000000u);
      size_t at = 0;
      for (const ExportStream& st : streams) {
        const auto [first, last_page] = Pages(st);
        const uint32_t from = std::max(first, w), to = std::min(last_page, window_end);
        if (from < to && stamps) FillExportWindow(window, w, from, to, *stamps);
        else if (from < to) std::memcpy(window + (from - w), before ? before->data() + at + (from - first) : g_memory->TranslatePhysical(from), to - from);
        at += last_page - first;
      }
    }
  }
  static std::atomic<int> unbased{0};
  if (!based && unbased++ < 4) {
    std::string regs;
    for (uint32_t r = 0x2006; r <= 0x200D; ++r) {
      char word[12];
      std::snprintf(word, sizeof(word), " %08X", state.Reg(r));
      regs += word;
    }
    RTLOG_INFO("native_gpu: flux d'export {:08X}-{:08X} sans COHER_DEST_BASE qui le couvre :{}", streams[0].start, streams[0].end, regs);
  }
}

void ExportAfter(const std::vector<ExportStream>& streams) {
  if (!g_renderer->ExportsPending()) return;
  g_renderer->FinishExports();
  static std::atomic<uint64_t> flushes{0}, bytes{0};
  uint64_t copied = 0;
  for (const ExportStream& st : streams) {
    for (uint32_t a = st.start & ~0xFFFu; a < st.end; a += 4096) {
      const uint32_t n = 4096;
      const uint8_t* from = ExportByPages() ? g_renderer->TakeExportedPage(a) : g_renderer->ExportedBytes(a, n);
      uint8_t* to = g_memory->TranslatePhysical(a);
      if (!from || !to || !std::memcmp(to, from, n)) continue;   // hors fenetre ou inchange
      std::memcpy(to, from, n);
      copied += n;
      HostWrote(a, n);
    }
  }
  g_renderer->GuestMemoryWritten();
  bytes += copied;
  if (++flushes <= 6 || flushes % 500 == 0) {
    RTLOG_INFO("native_gpu pm4: export memoire #{} : {} flux, {} Kio modifies (total {} Kio)", flushes.load(), streams.size(), copied >> 10, bytes.load() >> 10);
    if (flushes <= 6)
      for (const ExportStream& st : streams) RTLOG_INFO("  flux {:08X}-{:08X}", st.start, st.end);
  }
}

// Exports des dessins D3D (simulation de particules de Trials HD) : attendre le GPU au milieu de l'image coutait ~14 ms par image (le
// processeur ne prend plus d'avance). Les resultats sont recopies avant la suite d'exports suivante ou a la fin de l'image suivante, soit une
// image de retard. Seuls les mots que le GPU a changes sont recopies : ce que le jeu a ecrit entre-temps reste.
struct LateExport {
  uint64_t frame = 0;   // frame_serial a l'enregistrement
  std::vector<ExportStream> streams;
  std::vector<uint8_t> before;   // pages des flux avant les dessins
};
std::vector<LateExport> g_late_exports;   // fil de rendu
// Tampons `before` rendus par CopyLateExports : un vecteur neuf par suite de dessins agrandi page a page coutait 30 000 fautes de page par
// seconde (Trials HD, 23 % du coeur du fil de rendu dans le noyau).
std::vector<std::vector<uint8_t>> g_spare_before;   // fil de rendu

void CopyLateExports() {
  const uint64_t now = g_renderer->frame_serial();
  uint64_t copied = 0;
  bool done = false;
  std::erase_if(g_late_exports, [&](LateExport& late) {
    if (late.frame >= now) return false;   // image en cours : pas encore soumise
    if (late.frame + 1 == now) g_renderer->WaitPreviousExports();
    size_t at = 0;
    for (const ExportStream& st : late.streams) {
      const auto [from, to] = Pages(st);
      for (uint32_t a = from; a < to; a += 4096, at += 4096) {
        const uint8_t* result = g_renderer->ExportedBytes(a, 4096);
        const uint8_t* old = late.before.data() + at;
        if (!result || !std::memcmp(result, old, 4096)) continue;
        uint8_t* guest = g_memory->TranslatePhysical(a);
        for (uint32_t i = 0; i < 4096; i += 4)
          if (std::memcmp(result + i, old + i, 4)) std::memcpy(guest + i, result + i, 4);
        copied += 4096;
        HostWrote(a, 4096);
      }
    }
    if (g_spare_before.size() < 8) g_spare_before.push_back(std::move(late.before));
    return done = true;
  });
  if (!done) return;
  g_renderer->GuestMemoryWritten();
  static std::atomic<uint64_t> copies{0}, bytes{0};
  bytes += copied;
  if (const uint64_t n = ++copies; n <= 3 || n % 500 == 0)
    RTLOG_INFO("native_gpu: export memoire D3D, recopie #{} ({} Kio, total {} Kio)", n, copied >> 10, bytes.load() >> 10);
}

// Export memoire consomme sur le GPU (dessins PM4) : les resultats restent dans les fenetres, ou les dessins suivants les lisent (Renderer::
// SetExportLive) ; ils sont recopies en memoire invitee avant la suite d'exports de l'image suivante (une image de retard, comme les fences du GPU
// de la console). Attendre le GPU au milieu de l'image (deux fois par image en course de Trials Evolution) coutait 7 a 11 ms. Ce que le
// processeur ecrit entre-temps est pousse dans les fenetres mot a mot par les commandes du GPU : ce que le GPU a ecrit a cote reste.
// DASH_NGPU_EXPORT_SYNC=1 : attente et recopie apres chaque suite de dessins (ancien comportement).
bool ExportsOnGpu() {
  static const bool on = [] { const char* e = std::getenv("DASH_NGPU_EXPORT_SYNC"); return !e || e[0] != '1'; }();
  return on && ExportByPages();
}
struct GpuExportWindow {
  std::vector<uint32_t> stamps;   // par page : cachet de la derniere copie memoire invitee -> fenetre, 0 = jamais
  std::vector<uint8_t> shadow;    // ce qui a ete pousse (ou repris) : un mot de la fenetre qui en differe a ete ecrit par le GPU
  std::bitset<ng::Renderer::kExportWindowPages> live;   // pages dont les resultats ne sont peut-etre que dans la fenetre
};
std::map<uint32_t, GpuExportWindow> g_gpu_windows;   // par adresse de base ; fil de rendu
uint64_t g_gpu_export_frame = UINT64_MAX;            // image des derniers exports pas encore recopies
bool g_gpu_live_changed = false;

// Pousse dans la fenetre les pages de [from, to) que le processeur a changees.
void RefreshExportWindow(const uint8_t* window, uint32_t base, GpuExportWindow& w, uint32_t from, uint32_t to) {
  const auto index = [base](uint32_t page) { return (page - base) >> 12; };
  const auto current = [&](uint32_t page) { return w.stamps[index(page)] && !g_watcher->Changed(page, w.stamps[index(page)]); };
  for (uint32_t page = from; page < to;) {
    if (current(page)) {
      page += 4096;
      continue;
    }
    const bool never = !w.stamps[index(page)];
    uint32_t end = page + 4096;
    while (end < to && !current(end) && !w.stamps[index(end)] == never) end += 4096;
    const uint32_t stamp = g_watcher->Watch(page, end - page);   // avant la lecture : une ecriture pendant la copie la refera
    const uint8_t* guest = g_memory->TranslatePhysical(page);
    uint8_t* shadow = w.shadow.data() + (page - base);
    const uint8_t* dest = window + (page - base);
    const uint32_t size = end - page;
    if (never) {
      std::memcpy(shadow, guest, size);
      g_renderer->ExportUpload(dest, shadow, size);
    } else {
      for (uint32_t i = 0; i < size;) {
        if (!(i & 255) && !std::memcmp(guest + i, shadow + i, 256)) {
          i += 256;
          continue;
        }
        if (!std::memcmp(guest + i, shadow + i, 4)) {
          i += 4;
          continue;
        }
        uint32_t j = i + 4;
        while (j < size && std::memcmp(guest + j, shadow + j, 4)) j += 4;
        std::memcpy(shadow + i, guest + i, j - i);
        g_renderer->ExportUpload(dest + i, shadow + i, j - i);
        i = j;
      }
    }
    for (; page < end; page += 4096) w.stamps[index(page)] = stamp;
  }
}

// Attendre les exports pas encore recopies et reprendre en memoire invitee les mots que le GPU a changes.
void SettleExports() {
  if (g_gpu_export_frame == UINT64_MAX) return;
  if (g_gpu_export_frame >= g_renderer->frame_serial())
    g_renderer->FinishExports();   // image en cours : la soumettre et l'attendre
  else
    g_renderer->WaitPreviousExports();
  uint64_t copied = 0;
  for (auto& [base, w] : g_gpu_windows) {
    if (w.live.none()) continue;
    for (uint32_t p = 0; p < ng::Renderer::kExportWindowPages; ++p) {
      if (!w.live[p]) continue;
      const uint32_t page = base + (p << 12);
      uint32_t from_base = 0;
      const uint8_t* result = g_renderer->TakeExportedPage(page, &from_base);
      if (!result) continue;
      const auto owner = g_gpu_windows.find(from_base);
      if (owner == g_gpu_windows.end()) continue;
      uint8_t* shadow = owner->second.shadow.data() + (page - from_base);
      if (!std::memcmp(result, shadow, 4096)) continue;
      uint8_t* guest = g_memory->TranslatePhysical(page);
      bool wrote = false;
      for (uint32_t i = 0; i < 4096; i += 4) {
        if (!std::memcmp(result + i, shadow + i, 4)) continue;
        if (!std::memcmp(guest + i, shadow + i, 4)) {   // le processeur n'a rien ecrit depuis : le mot du GPU
          std::memcpy(guest + i, result + i, 4);
          wrote = true;
        }
        std::memcpy(shadow + i, result + i, 4);
      }
      if (!wrote) continue;
      copied += 4096;
      HostWrote(page, 4096);
    }
    w.live.reset();
  }
  g_gpu_export_frame = UINT64_MAX;
  g_renderer->SetExportLive({});
  g_renderer->GuestMemoryWritten();
  static std::atomic<uint64_t> copies{0}, bytes{0};
  bytes += copied;
  if (const uint64_t n = ++copies; n <= 3 || n % 500 == 0)
    RTLOG_INFO("native_gpu pm4: export memoire sur le GPU, recopie #{} ({} Kio, total {} Kio)", n, copied >> 10, bytes.load() >> 10);
}

// Fenetres d'un dessin exportant : les ouvrir et y pousser ce que le processeur a change dans les pages de ses flux.
void ExportBeforeGpu(const xenos::DeviceState& state, const std::vector<ExportStream>& streams) {
  if (g_gpu_export_frame != UINT64_MAX && g_gpu_export_frame < g_renderer->frame_serial()) SettleExports();   // ceux de l'image d'avant
  if (!g_renderer->export_refresh)
    g_renderer->export_refresh = [](uint32_t base, uint32_t from, uint32_t to) {
      const auto it = g_gpu_windows.find(base);
      const uint8_t* window = g_renderer->ExportedBytes(base, ng::Renderer::kExportWindowSize);
      if (it == g_gpu_windows.end() || !window) return;
      RefreshExportWindow(window, base, it->second, from & ~0xFFFu, (to + 0xFFFu) & ~0xFFFu);
      g_renderer->ExportUploadDone();
    };
  for (uint32_t r = 0x2006; r <= 0x200D; ++r) {
    const uint32_t b = state.Reg(r) & 0x1FFFFFFF;
    if (!b) continue;
    uint32_t last = b;
    for (const ExportStream& st : streams)
      if (st.end > b && st.start < b + 4 * ng::Renderer::kExportWindowSize) last = std::max(last, std::min<uint32_t>(st.end, b + 4 * ng::Renderer::kExportWindowSize));
    for (uint32_t at = b; at < last; at += ng::Renderer::kExportWindowSize) {
      if (g_renderer->ExportWindowsFull(at)) {   // une fenetre va etre reprise : tout recopier d'abord
        SettleExports();
        g_gpu_windows.clear();
      }
      bool fresh = false;
      uint8_t* window = g_renderer->ExportWindow(at, fresh);
      if (!window) continue;
      GpuExportWindow& w = g_gpu_windows[at];
      if (fresh || w.stamps.empty()) {
        w.stamps.assign(ng::Renderer::kExportWindowPages, 0);
        w.shadow.resize(ng::Renderer::kExportWindowSize);
        w.live.reset();
      }
      const uint32_t window_end = std::min<uint32_t>(at + ng::Renderer::kExportWindowSize, 0x20000000u);
      for (const ExportStream& st : streams) {
        const auto [first, last_page] = Pages(st);
        const uint32_t from = std::max(first, at), to = std::min(last_page, window_end);
        if (from >= to) continue;
        RefreshExportWindow(window, at, w, from, to);
        for (uint32_t page = from; page < to; page += 4096) {
          g_gpu_live_changed |= !w.live[(page - at) >> 12];
          w.live.set((page - at) >> 12);
        }
      }
    }
  }
  g_renderer->ExportUploadDone();
  g_gpu_export_frame = g_renderer->frame_serial();
}

// Apres le dessin exportant : les pages dont la derniere version est dans les fenetres.
void PublishExports() {
  if (!std::exchange(g_gpu_live_changed, false)) return;
  std::vector<ng::Renderer::ExportLive> ranges;
  for (const auto& [base, w] : g_gpu_windows)
    for (uint32_t p = 0; p < ng::Renderer::kExportWindowPages;) {
      if (!w.live[p]) {
        ++p;
        continue;
      }
      uint32_t end = p + 1;
      while (end < ng::Renderer::kExportWindowPages && w.live[end]) ++end;
      ranges.push_back({base + (p << 12), base + (end << 12), base});
      p = end;
    }
  g_renderer->SetExportLive(ranges);
}

// Le dessin lit-il (fetch constantes de sommets ou base de texture) dans un des flux ?
bool FetchesStreams(const xenos::DeviceState& state, const std::vector<ExportStream>& streams) {
  const auto overlaps = [&](uint32_t from, uint32_t to) {
    for (const ExportStream& st : streams)
      if (from < st.end && to > st.start) return true;
    return false;
  };
  for (uint32_t r = 0x4800; r < 0x48C0; r += 6) {
    const uint32_t word = state.Reg(r);
    if ((word & 3) == 2) {
      const uint32_t base = state.Reg(r + 1) & 0x1FFFF000;
      if (overlaps(base, base + 4096)) return true;
      continue;
    }
    for (uint32_t v = r; v < r + 6; v += 2) {
      const uint32_t address = state.Reg(v), size = state.Reg(v + 1);
      if ((address & 3) == 3 && overlaps(address & 0x1FFFFFFC, (address & 0x1FFFFFFC) + (size & 0x3FFFFFC))) return true;
    }
  }
  return false;
}

void RenderDeferredCalls(Frame& frame, bool read_back = false) {
  // Flux des dessins exportants enregistres dont le resultat n'est pas encore en memoire invitee : une suite de dessins vers les memes flux ne
  // demande qu'une attente du GPU, avant le premier appel qui peut les lire (Trials Evolution : 12 dessins de suite, une attente chacun = le GPU
  // et le fil de rendu l'un apres l'autre). DASH_NGPU_EXPORT_FULL=1 : attente apres chaque dessin.
  std::vector<ExportStream> pending;
  const auto finish = [&] {
    if (pending.empty()) return;
    ExportAfter(pending);
    pending.clear();
  };
  bool gpu_batch = false;   // suite de dessins exportant sur le GPU pas encore soumise
  const auto submit = [&] {
    if (!std::exchange(gpu_batch, false)) return;
    g_renderer->SubmitExports();   // le GPU commence tout de suite
  };
  // Dessin qui n'a rien dessine : il lit par le processeur (texture, indices, sommets a convertir) une plage exportee.
  const auto retried = [&] {
    if (!g_renderer->TakeExportRetry()) return false;
    static std::atomic<uint64_t> retries{0};
    if (const uint64_t n = ++retries; n <= 3 || n % 500 == 0) RTLOG_INFO("native_gpu pm4: export relu par le processeur, attente #{}", n);
    SettleExports();
    gpu_batch = false;
    return true;
  };
  LateExport batch;   // suite de dessins D3D exportant vers les memes flux, en cours
  const auto seal = [&] {
    if (batch.streams.empty()) return;
    g_renderer->SubmitExports();   // le GPU commence tout de suite, et l'image suivante n'attend que ces exports-la
    batch.frame = g_renderer->frame_serial();
    g_late_exports.push_back(std::move(batch));
    batch = {};
  };
  StateAssembler assembler;   // l'etat de l'appel, mis a jour bloc par bloc
  for (DeferredCall& call : frame.calls) {
    if (call.kind != DeferredCall::Kind::kDraw || !call.exports_memory) {
      finish();
      submit();
    }
    if (call.kind == DeferredCall::Kind::kQueryBegin) {
      g_renderer->BeginOcclusionQuery(call.query);
      continue;
    }
    if (call.kind == DeferredCall::Kind::kQueryEnd) {
      g_renderer->EndOcclusionQuery(call.query, call.query_id);
      continue;
    }
    const xenos::DeviceState state{assembler.Load(frame.arena, call.state)};
    std::vector<ExportStream> streams;
    if (call.kind == DeferredCall::Kind::kDraw && call.exports_memory && ExportsEnabled()) streams = ExportStreams(state);
    if (streams != batch.streams) seal();
    if (!pending.empty() && (call.late_exports || streams != pending || FetchesStreams(state, pending))) finish();
    switch (call.kind) {
      case DeferredCall::Kind::kDraw:
        call.draw.state = state;
        if (call.inline_vertices != SIZE_MAX) call.draw.inline_vertices = frame.arena.data() + call.inline_vertices;
        if (call.inline_indices != SIZE_MAX) call.draw.inline_indices = frame.arena.data() + call.inline_indices;
        if (call.vs_physical != SIZE_MAX) call.draw.vs_physical = frame.arena.data() + call.vs_physical;
        call.draw.exact_textures = call.exports_memory;
        if (call.late_exports && !streams.empty()) {
          const bool first = batch.streams.empty();
          if (first) CopyLateExports();
          if (first && batch.before.capacity() == 0 && !g_spare_before.empty()) {
            batch.before = std::move(g_spare_before.back());
            g_spare_before.pop_back();
          }
          ExportBefore(call.draw.state, streams, first, &batch.before);
          g_renderer->Draw(call.draw);
          if (retried()) g_renderer->Draw(call.draw);
          batch.streams = std::move(streams);
        } else if (!streams.empty() && ExportsOnGpu()) {
          ExportBeforeGpu(call.draw.state, streams);
          g_renderer->Draw(call.draw);
          if (retried()) {
            ExportBeforeGpu(call.draw.state, streams);
            g_renderer->Draw(call.draw);
          }
          PublishExports();
          gpu_batch = true;
        } else {
          ExportBefore(call.draw.state, streams, true, nullptr);
          g_renderer->Draw(call.draw);
          if (retried()) g_renderer->Draw(call.draw);
          if (!streams.empty()) {
            pending = std::move(streams);
            if (!ExportByPages()) finish();
          }
        }
        break;
      case DeferredCall::Kind::kClear:
        call.clear.state = state;
        g_renderer->Clear(call.clear);
        break;
      case DeferredCall::Kind::kResolve:
        call.resolve.state = state;
        g_renderer->Resolve(call.resolve);
        if (call.resolve.unscaled) {
          const uint32_t info = state.Reg(0x231B), pitch = state.Reg(0x231A) & 0x3FFF, height = (state.Reg(0x231A) >> 16) & 0x3FFF;
          if (const uint32_t dest = state.Reg(0x2319) & 0xFFFFF000; dest && pitch && height)
            ReadTrapArmAny(dest, pitch * height * (((info >> 7) & 0x3F) == 26 ? 8 : 4),
                           std::to_string(pitch) + "x" + std::to_string(height) + " fmt " + std::to_string((info >> 7) & 0x3F) + (call.resolve.flags & 4 ? " prof" : ""));
        }
        if (read_back) {
          ReadBackResolve(call, state);
        } else if (call.resolve.unscaled) {
          QueueResolveReadback(call, state);
          if (static const bool smallReadback = std::getenv("XD_PM4_SMALL_READBACK") != nullptr; smallReadback) ReadBackSmallResolve(call, state);
        } else {
          QueueD3dReadback(call, state);
        }
        break;
      default: break;   // requetes : traitees plus haut
    }
  }
  finish();
  submit();
  seal();
  CopyLateExports();   // ceux de l'image precedente si cette image n'exporte plus
  if (g_gpu_export_frame != UINT64_MAX && g_gpu_export_frame < g_renderer->frame_serial()) SettleExports();
}

// ---- fil de rendu : une image a la fois pendant que le jeu enregistre la suivante (le GPU de la console a une image de retard) ----
std::mutex g_queue_mutex;
std::condition_variable g_queue_cv;
std::optional<Frame> g_queued;
uint64_t g_pm4_read = 0;      // dernier morceau PM4 dont les dessins ont lu la memoire du jeu (sous g_queue_mutex)
struct Pm4Fence {
  uint64_t ticket;            // ecrite quand ce morceau a lu sa memoire
  uint32_t* target;
  uint32_t value;
};
std::deque<Pm4Fence> g_pm4_fences;   // dans l'ordre du flux (sous g_queue_mutex)
void StoreFence(uint32_t* target, uint32_t value) { std::atomic_ref(*target).store(value, std::memory_order_release); }
bool g_frame_open = false;    // fil de rendu : image PM4 commencee, sa suite arrive
// Rampe d'affichage du jeu a appliquer par le fil de rendu (XdFrontOnGammaRamp), 10 bits par canal, rouge en haut. Sous g_queue_mutex.
std::optional<std::array<uint32_t, 256>> g_ramp_pending;
// Travail d'un peripherique NUI a rendre et relire avant un rappel InsertCallback (XdFrontOnInsertCallback attend `done`).
struct NuiJob {
  Frame frame;
  bool done = false;
};
std::deque<NuiJob*> g_nui_jobs;
std::atomic<uint64_t> g_rendered{0};
std::chrono::steady_clock::duration g_thread_time{};

void WritePpm10(const std::string& path, const uint32_t* pixels, uint32_t width, uint32_t height) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  std::fprintf(f, "P6\n%u %u\n255\n", width, height);
  for (size_t i = 0; i < size_t(width) * height; ++i) {
    const uint8_t rgb[3] = {uint8_t((pixels[i] & 1023) >> 2), uint8_t(((pixels[i] >> 10) & 1023) >> 2),
                            uint8_t(((pixels[i] >> 20) & 1023) >> 2)};
    std::fwrite(rgb, 1, 3, f);
  }
  std::fclose(f);
}

// Fil de presentation : VkPresentPacked attend le compositeur (file FIFO, 60 Hz) -- mesure RADV 19/12 : 13 a 20 ms par image
// sur le fil de rendu, serialise avec les 10 ms d'enregistrement des dessins (31-44 i/s au lieu de 60). L'image est retenue ici
// (copiee si sa memoire n'est pas partageable) puis presentee par un fil a part ; le fil de rendu n'attend que si l'image precedente
// n'est pas encore prise en charge (1 image en attente au plus : le fil de rendu garde ainsi le rythme du compositeur).
struct PresentJob {
  ng::Renderer::PresentedImage image;  // sans `memory` : les pixels sont dans `copy`
  std::vector<uint32_t> copy;
  bool pending = false;
};
PresentJob g_present_job;
std::mutex g_present_mutex;
std::condition_variable g_present_cv;

void PresentThread() {
  std::vector<uint32_t> copy;
  for (;;) {
    ng::Renderer::PresentedImage image;
    {
      std::unique_lock<std::mutex> lock(g_present_mutex);
      g_present_cv.wait(lock, [] { return g_present_job.pending; });
      copy.swap(g_present_job.copy);
      image = std::move(g_present_job.image);
      g_present_job.image = {};
      g_present_job.pending = false;
    }
    g_present_cv.notify_all();
    ngpu::VkPresentPacked(image.memory ? image.pixels : copy.data(), image.width, image.height, image.memory, image.memory_bytes);
  }
}

// `composed` : image refaite par le processeur (HUD), a presenter a la place de celle du moteur ; son tampon est echange, sans copie.
void SubmitPresent(ng::Renderer::PresentedImage image, std::vector<uint32_t>* composed) {
  static const bool threaded = [] { const char* e = std::getenv("XD_PRESENT_THREAD"); return !(e && e[0] == '0'); }();
  if (!threaded) {
    if (composed) ngpu::VkPresentPacked(composed->data(), image.width, image.height);
    else ngpu::VkPresentPacked(image.pixels, image.width, image.height, image.memory, image.memory_bytes);
    return;
  }
  static std::once_flag started;
  std::call_once(started, [] { std::thread(PresentThread).detach(); });
  std::unique_lock<std::mutex> lock(g_present_mutex);
  g_present_cv.wait(lock, [] { return !g_present_job.pending; });
  if (composed) {
    g_present_job.copy.swap(*composed);
    image.lease.reset();
    image.memory.reset();
  } else if (!image.memory) {
    g_present_job.copy.assign(image.pixels, image.pixels + size_t(image.width) * image.height);
  }
  g_present_job.image = std::move(image);
  g_present_job.pending = true;
  lock.unlock();
  g_present_cv.notify_all();
}

// Le moteur a une image de retard : presented() est l'image precedente, deja terminee (nulle si elle n'avait pas de tampon avant,
// comme un travail NUI seul : l'image d'affichage d'avant est alors presentee apres ce travail).
void PresentFinished() {
  if (const uint32_t* pixels = g_renderer->presented()) {
    ng::Renderer::PresentedImage image = g_renderer->presented_image();
    const uint32_t w = image.width, h = image.height;
    const uint64_t n = ++g_rendered;
    static std::vector<uint32_t> composed;  // comme le Dashboard (native_gpu/src/front_profile.cpp) : le HUD de XAM par-dessus l'image du titre
    if (ngpu::HudComposite && ngpu::HudComposite(pixels, w, h, composed)) pixels = composed.data();
    const int32_t dump = RTCVAR_GET(native_gpu_dump_frame);
    if (dump > 0 && uint64_t(dump) == n && !RTCVAR_GET(native_gpu_dump_path).empty()) {
      WritePpm10(RTCVAR_GET(native_gpu_dump_path), pixels, w, h);
      RTLOG_INFO("native_gpu: frame {} written to {}", n, RTCVAR_GET(native_gpu_dump_path));
    }
    SubmitPresent(std::move(image), pixels == composed.data() ? &composed : nullptr);
    if (n == 1) RTLOG_INFO("native_gpu: first native frame presented ({}x{})", w, h);
  }
}

// Mesure (DASH_NGPU_DIAG=1, mode PM4) : temps du fil de rendu par phase, moyennes sur 300 images, journal « native_gpu diag ».
struct RenderDiag {
  double wait_ms = 0, calls_ms = 0, end_ms = 0, present_ms = 0, block_ms = 0;   // block_ms : lecteur PM4 attendant que le fil de rendu soit libre
  double submit_ms = 0;
  uint64_t submits = 0, frames = 0, calls = 0;
};
RenderDiag g_diag;
std::atomic<uint64_t> g_diag_block_us{0};
const bool g_diag_on = std::getenv("DASH_NGPU_DIAG") != nullptr;
double MsSince(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }

// Destinations ecrites en memoire invitee par le noyau NUI depuis l'image precedente : une texture resolue que ce moteur-ci tiendrait pour
// la meme adresse (passes de la NUI vues a l'enregistrement de ses tampons) masquerait la memoire.
std::mutex g_nui_written_mutex;
std::set<uint32_t> g_nui_written;
void ForgetNuiWritten() {
  std::set<uint32_t> written;
  {
    std::lock_guard<std::mutex> lock(g_nui_written_mutex);
    written.swap(g_nui_written);
  }
  for (uint32_t address : written) g_renderer->ForgetResolved(address);
  if (!written.empty()) g_renderer->GuestMemoryWritten();
}

// Reponses des requetes d'occlusion finies par le GPU. `idle` : le fil de rendu n'a rien d'autre a faire (delais des requetes jamais confiees).
void AnswerQueries(bool idle) {
  static std::vector<ng::Renderer::OcclusionResult> results;   // fil de rendu
  results.clear();
  g_renderer->TakeOcclusionResults(results);
  for (const auto& r : results) XdFrontQueryAnswer(r.id, r.samples);
  if (idle && !g_renderer->occlusion_pending()) XdFrontQueryTimeouts();
}

void RenderFrame(Frame& frame) {
  const auto start = std::chrono::steady_clock::now();
  static double parts_ms = 0;        // morceaux precedents de l'image (diagnostic)
  static size_t parts_calls = 0;
  if (!g_frame_open) {
    ForgetNuiWritten();
    g_renderer->SetRenderScale(runtime::ui::RenderScale());  // résolution choisie dans les réglages (ou cvar render_scale)
    g_renderer->SetWidth(float(RTCVAR_GET(native_gpu_aspect)) / 16.0f);
    g_renderer->BeginFrame();
    parts_ms = 0;
    parts_calls = 0;
  } else if (frame.after_fence) {
    g_renderer->GuestMemoryReused();
  }
  for (Frame& other : frame.before) RenderDeferredCalls(other);
  RenderDeferredCalls(frame);
  if (frame.ticket) {
    {
      std::lock_guard<std::mutex> lock(g_queue_mutex);
      g_pm4_read = frame.ticket;
      for (; !g_pm4_fences.empty() && g_pm4_fences.front().ticket <= frame.ticket; g_pm4_fences.pop_front())
        StoreFence(g_pm4_fences.front().target, g_pm4_fences.front().value);
    }
    g_queue_cv.notify_all();
  }
  const auto t1 = std::chrono::steady_clock::now();
  g_frame_open = frame.part;
  if (frame.part) {
    g_thread_time += t1 - start;
    parts_ms += std::chrono::duration<double, std::milli>(t1 - start).count();
    parts_calls += frame.calls.size();
    return;
  }
  g_renderer->EndFrame(frame.front_buffer);
  AnswerQueries(false);
  FlushResolveReadbacks();
  ++g_readback_serial;
  const auto t2 = std::chrono::steady_clock::now();
  PresentFinished();
  const auto t3 = std::chrono::steady_clock::now();
  g_thread_time += t3 - start;
  if (g_diag_on) {
    g_diag.calls_ms += parts_ms + std::chrono::duration<double, std::milli>(t1 - start).count();
    g_diag.end_ms += std::chrono::duration<double, std::milli>(t2 - t1).count();
    g_diag.present_ms += std::chrono::duration<double, std::milli>(t3 - t2).count();
    g_diag.calls += parts_calls + frame.calls.size();
    if (++g_diag.frames == 300) {
      const double n = 300;
      RTLOG_INFO("native_gpu diag : par image {:.2f} ms appels (dont {:.2f} ms en {:.1f} soumissions-attentes), {:.2f} ms EndFrame, {:.2f} ms presentation, {:.2f} ms attente d'image ; lecteur bloque {:.2f} ms ; {:.0f} appels",
                  g_diag.calls_ms / n, (g_renderer->submit_wait_ms() - g_diag.submit_ms) / n, double(g_renderer->submit_waits() - g_diag.submits) / n,
                  g_diag.end_ms / n, g_diag.present_ms / n, g_diag.wait_ms / n, g_diag_block_us.exchange(0) / 1000.0 / n, g_diag.calls / n);
      g_diag = RenderDiag{};
      g_diag.submit_ms = g_renderer->submit_wait_ms();
      g_diag.submits = g_renderer->submit_waits();
    }
  }
}

// Travail NUI seul, ses Resolve relus en memoire invitee au fil de l'eau (un Resolve suivant peut lire la cible d'un precedent).
void RenderNuiJob(Frame& frame) {
  const auto start = std::chrono::steady_clock::now();
  if (!g_frame_open) g_renderer->BeginFrame();
  for (Frame& other : frame.before) RenderDeferredCalls(other, true);
  RenderDeferredCalls(frame, true);
  if (!g_frame_open) {
    g_renderer->EndFrame(0);
    PresentFinished();
  }
  if (static const int delay_ms = [] { const char* e = std::getenv("XD_PM4_RENDER_DELAY_MS"); return e ? std::atoi(e) : 0; }(); delay_ms > 0)  // diagnostic
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
  g_thread_time += std::chrono::steady_clock::now() - start;
}

void LogRendererIssues() {
  static std::map<std::string, uint32_t> logged;
  for (const auto& [what, count] : g_renderer->stats()) {
    static const bool all = std::getenv("DASH_NGPU_STATS") != nullptr;  // diagnostic : tous les compteurs du moteur
    if (!all && what.find("skipped") == std::string::npos && what.find("vertex element") == std::string::npos &&
        what.find("heap full") == std::string::npos) {
      continue;
    }
    uint32_t& last = logged[what];
    if (count >= last * 10 + 1) {
      last = count;
      RTLOG_WARN("native_gpu: {} ({}x)", what, count);
    }
  }
}

void RendererThread() {
  g_render_tid = std::this_thread::get_id();
  for (;;) {
    Frame frame;
    NuiJob* job = nullptr;
    std::optional<std::array<uint32_t, 256>> ramp;
    {
      const auto wait_start = std::chrono::steady_clock::now();
      std::unique_lock<std::mutex> lock(g_queue_mutex);
      const auto work = [] { return g_queued.has_value() || !g_nui_jobs.empty(); };
      // Requetes d'occlusion : le jeu attend leurs reponses sans rien confier (GetData en boucle). Sans travail, elles sont relevees ici.
      while (!work()) {
        // Image commencee : ses requetes ne sont pas encore au GPU, seuls les delais comptent.
        const auto pause = XdFrontQueryPause(!g_frame_open && g_renderer->occlusion_pending());
        if (pause.count() == 0) {
          g_queue_cv.wait(lock, [&] { return work() || XdFrontQueryPause(false).count() != 0; });
          continue;
        }
        if (g_queue_cv.wait_for(lock, pause, work)) break;
        lock.unlock();
        if (g_frame_open) XdFrontQueryTimeouts();
        else AnswerQueries(true);
        lock.lock();
      }
      if (g_diag_on) g_diag.wait_ms += MsSince(wait_start);
      // Une image deja confiee passe d'abord : elle porte le travail NUI plus ancien (Frame::before).
      if (g_queued) {
        frame = std::move(*g_queued);
        g_queued.reset();
      } else {
        job = g_nui_jobs.front();
        g_nui_jobs.pop_front();
      }
      ramp.swap(g_ramp_pending);
    }
    if (ramp) g_renderer->SetGammaRamp(ramp->data());
    if (job) {
      RenderNuiJob(job->frame);
      RecycleFrame(job->frame);
      {
        std::lock_guard<std::mutex> lock(g_queue_mutex);
        job->done = true;
      }
      g_queue_cv.notify_all();
    } else {
      g_queue_cv.notify_all();   // la place est libre des maintenant : le jeu qui attend y met son image sans attendre la fin de ce rendu
      g_render_stamp = frame.watch_stamp;
      RenderFrame(frame);
      g_render_stamp = 0;
      static uint32_t rendered = 0;
      if (!frame.part && ++rendered % 300 == 0) {
        LogRendererIssues();
        if (frame.watch_stamp)
          RTLOG_INFO("native_gpu pm4: image {} : {} tests de page sale, {} vrais, {} ecrits apres la fin de l'image rendue par le jeu ({} par le fil de rendu)", rendered, g_dirty_checks.load(), g_dirty_true.load(), g_dirty_late.load(), g_dirty_late_render.load());
      }
      RecycleFrame(frame);
    }
  }
}

}  // namespace

// Rampe d'affichage composee par le D3D (rampe du jeu puis gamma de l'ecran) et rangee dans le D3DDevice : lue apres SetGammaRamp et
// SetPWLGamma, retrouvees par leur structure (tools/d3d_match.py, gamma_ramp_functions) ; le D3D les appelle des la creation du
// peripherique. 3 canaux (rouge, vert, bleu) de 256 mots de 16 bits, valeur sur 10 bits en haut : 256 entrees (SetGammaRamp, tampon
// avant en 8 bits), ou 128 segments {base, ecart} (SetPWLGamma, tampon avant en 10 bits) echantillonnes ici aux 256 niveaux.
void XdFrontOnGammaRamp(uint8_t* base, uint32_t address, bool pwl) {
  std::array<uint32_t, 256> ramp{};
  uint32_t any = 0;
  for (uint32_t c = 0; c < 3; ++c) {
    const uint32_t channel = address + 512 * c;
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t v;
      if (!pwl) {
        v = RT_LOAD_U16(channel + 2 * i) >> 6;
      } else {
        const uint32_t x = (i * 1023 + 127) / 255, segment = channel + 4 * (x >> 3);
        v = std::min<uint32_t>(1023, (RT_LOAD_U16(segment) >> 6) + (RT_LOAD_U16(segment + 2) >> 6) * (x & 7) / 8);
      }
      any |= v;
      ramp[i] |= v << (20 - 10 * c);
    }
  }
  if (!any) return;   // peripherique pas encore rempli : l'approximation reste
  std::lock_guard<std::mutex> lock(g_queue_mutex);
  static std::array<uint32_t, 256> last{};
  if (ramp == last) return;
  last = ramp;
  g_ramp_pending = ramp;
  RTLOG_INFO("native_gpu : rampe d'affichage du jeu ({}), niveau 32 -> {}, niveau 128 -> {} sur 1023", pwl ? "PWL" : "256 entrees", ramp[32] & 1023, ramp[128] & 1023);
}

// ---- crochets de la XDK D3D (d3d_hooks.generated.inc : ils appellent XdFrontOnCall apres l'appel d'origine) ----
#include "d3d_hooks.generated.inc"

void XdFrontOnShaderCreate(uint8_t* base, uint32_t object, uint32_t container) { OnShaderCreate(base, object, container); }
void XdFrontOnShaderCreateInPlace(uint8_t* base, uint32_t object, uint32_t physical) { OnShaderCreateInPlace(base, object, physical); }

void XdFrontOnGpuConstants(uint8_t* base, uint32_t device, uint32_t pixel, uint32_t start, uint32_t count, uint32_t address) {
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  if (!g_recs.count(device)) return;   // peripherique pas encore capture
  g_cur = &Rec(device);
  FlushPendingConstants(base);   // le bloc precedent est ecrit : le jeu ne reserve le suivant qu'apres
  if (!address || !count) return;
  g_cur->pending.push_back({address, start, count, pixel != 0});
  ++g_cur->constant_sets;
}

// Os des avatars de Kinect Adventures! (c40..., 82A7C990) : sans cela leurs dessins lisaient la palette laissee dans l'ombre par d'autres
// personnages. Range dans l'ombre plutot que par-dessus (gpu_constants) : le dernier ecrit gagne, comme dans les registres du GPU.
void XdFrontOnLoadVertexConstants(uint8_t* base, uint32_t device, uint32_t start, uint32_t count, uint32_t buffer) {
  if (!buffer || start >= 256 || !g_memory) return;
  const uint32_t address = RT_LOAD_U32(buffer + 24);   // donnees de l'objet, comme un tampon d'indices
  if (!address) return;
  std::memcpy(base + device + Layout().vertex_constants + 16 * start, g_memory->TranslatePhysical(g_memory->GetPhysicalAddress(address)),
              16 * std::min(count, 256 - start));
}

namespace {
// Diagnostic (Trials Fusion 11/12 : « draw without a bound shader », vs/ps lus nuls a la disposition du profil) : aux premiers
// dessins sans shader lie, cherche dans le peripherique les mots egaux a un objet shader cree par le jeu (OnShaderCreate) et journalise
// leur decalage ; donne ou le jeu range reellement les shaders courants.
uint32_t g_diag_device = 0;   // peripherique du dernier appel D3D crochete (les dessins en ligne sont fermes plus tard)
void DiagnoseUnbound(uint8_t* base, uint32_t device) {
  static int shown = 0;
  if (shown++ >= 4) return;
  RTLOG_INFO("native_gpu: diag device {:08X} : disposition du profil vs +{} ps +{} ib +{}", device, Layout().vertex_shader,
              Layout().pixel_shader, Layout().index_buffer);
  std::lock_guard<std::mutex> lock(g_shader_mutex);
  int found = 0;
  for (uint32_t off = 0; off < 0x10000; off += 4) {
    const uint32_t w = RT_LOAD_U32(device + off);
    if (!w) continue;
    for (const auto& [obj, so] : g_objects) {
      if (w >= obj && w < obj + 0x200) {   // l'objet lui-meme ou un champ interne
        RTLOG_INFO("native_gpu: diag device+{} = {:08X} = objet shader {:08X} +{} (hachage connu : {})", off, w, obj, w - obj,
                    so.key != 0);
        ++found;
        break;
      }
    }
    if (found >= 32) break;
  }
  { int n = 0; for (const auto& [obj, so] : g_objects) { if (n++ < 6) RTLOG_INFO("native_gpu: diag objet {:08X} taille {}", obj, so.physical_size); } }
  RTLOG_INFO("native_gpu: diag : {} objet(s) shader dans l'ombre ({} objets crees)", found, g_objects.size());
}
}  // namespace

namespace {
// Dessin a sommets en ligne ouvert par BeginVertices : D3D emet le paquet et l'etat des BeginVertices, le jeu ecrit les sommets
// ensuite. Sans crochet EndVertices (fonction de trois instructions, fondue dans le code des XDK tardives), le dessin est clos au
// prochain appel D3D suivi du meme peripherique.

// Diagnostic : XD_DRAWSTACK=<32 bits de poids faible d'une cle de VS ou de PS, ou *> : code du jeu qui demande ces dessins (chaine d'appels
// invitee, une ligne par chaine distincte, puis a chaque dizaine). Atteint les appels par table virtuelle, que `xd desasm --qui` ne voit pas.
const char* DrawStackFilter() {
  static const char* filter = std::getenv("XD_DRAWSTACK");
  return filter;
}
bool SafeLoadU32(const uint8_t* base, uint32_t address, uint32_t& value) {   // le haut de la pile d'un fil n'est pas suivi de memoire
  iovec to{&value, 4}, from{const_cast<uint8_t*>(base) + address, 4};
  if (process_vm_readv(getpid(), &to, 1, &from, 1, 0) != 4) return false;
  value = __builtin_bswap32(value);
  return true;
}
void CaptureDrawStack(uint8_t* base, const PPCContext& before) {
  uint32_t* out = g_cur->stack;
  std::fill_n(out, std::size(g_cur->stack), 0u);
  *out++ = uint32_t(before.lr);
  for (uint32_t sp = before.r1.u32; out != std::end(g_cur->stack);) {   // adresse de retour rangee a -8 du cadre de l'appelant
    uint32_t caller = 0, address = 0;
    if (!SafeLoadU32(base, sp, caller) || caller <= sp || caller - sp > 0x100000u || !SafeLoadU32(base, caller - 8, address)) break;
    *out++ = address;
    sp = caller;
  }
}
void LogDrawStack(const ng::DrawCall& call) {
  static const uint32_t wanted = uint32_t(std::strtoull(DrawStackFilter(), nullptr, 16));
  if (*DrawStackFilter() != '*' && uint32_t(call.vs_key) != wanted && uint32_t(call.ps_key) != wanted) return;
  static std::map<std::string, uint64_t> seen;   // sous g_rec_mutex
  std::string chain;
  for (const uint32_t address : g_cur->stack)
    if (address) chain += fmt::format(" {:08X}", address);
  const uint64_t n = ++seen[chain];
  if ((n == 1 && seen.size() <= 200) || n == 10 || n == 1000)
    RTLOG_INFO("[drawstack] vs {:016X} ps {:016X} prim {} count {} ({}x) :{}", call.vs_key, call.ps_key, call.primitive, call.count, n, chain);
}

void RecordDraw(uint8_t* base, ng::DrawCall call, size_t state_offset, uint32_t vs, uint32_t ps) {
  static uint64_t unbound = 0;
  // Sans pixel shader (SetPixelShader(NULL)) : dessin de profondeur / stencil seuls, cle 0 pour le noyau (passe de profondeur prealable des
  // moteurs Unreal : sans elle, tout le decor echoue ensuite au test de profondeur).
  if (!vs) {   // aucun shader lie dans l'ombre : le jeu les charge par une autre voie que Set{Vertex,Pixel}Shader
    DiagnoseUnbound(base, g_diag_device);
    if (++unbound == 1 || unbound % 5000 == 0) {
      RTLOG_WARN("native_gpu: draw without a bound shader in the device shadow (vs {:08X}, ps {:08X}) : skipped ({}x)", vs, ps,
                  unbound);
    }
    return;
  }
  // Objet jamais vu par un crochet de creation (copie memoire d'un objet existant, constructeur non crochete) mais qui porte un conteneur :
  // enregistre au dessin, la partie physique etant celle que l'objet designe.
  for (const uint32_t object : {vs, ps}) {
    if (!object) continue;
    {
      std::lock_guard<std::mutex> lock(g_shader_mutex);
      if (g_objects.count(object)) continue;
    }
    for (uint32_t off = 8; off <= 1024; off += 4) {
      if ((RT_LOAD_U32(object + off) & 0xFFFFFFEE) == 0x102A1100) {
        OnShaderCreate(base, object, object + off, ShaderPhysicalPart(base, object, off));
        break;
      }
    }
  }
  const ShaderObject vertex = FindShaderObject(vs);
  const ShaderObject pixel = FindShaderObject(ps);
  call.vs_key = vertex.key;
  call.ps_key = pixel.key;
  // D3DRS_VIEWPORTENABLE a FALSE (PA_CL_VTE_CNTL = 0x400) : passes plein ecran aux sommets donnes en pixels (toutes celles de Crackdown,
  // etalees de 25 a 100 % en largeur et de 0 a 75 % en hauteur quand le moteur les prenait pour des coordonnees normalisees).
  call.window_coords_vte = true;
  if (DrawStackFilter()) LogDrawStack(call);
  if (Trace()) {   // paires de shaders distinctes (les 80 premieres) : ce que le jeu dessine, et quand
    static std::set<std::pair<uint64_t, uint64_t>> pairs;
    static const auto t0 = std::chrono::steady_clock::now();
    if (pairs.size() < 80 && pairs.emplace(vertex.key, pixel.key).second) {
      RTLOG_INFO("native_gpu trace: new draw vs {:016X} ps {:016X} primitive {} count {} at {:.1f}s", vertex.key, pixel.key,
                  call.primitive, call.count, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
  }
  if (!vertex.key || !pixel.key) {   // objet jamais vu par un crochet de creation (ou de microcode inconnu) : dit lequel, une fois
    static std::unordered_set<uint32_t> reported;
    for (const uint32_t object : {vertex.key ? 0u : vs, pixel.key ? 0u : ps}) {
      if (object && reported.insert(object).second && reported.size() <= 12) {
        std::lock_guard<std::mutex> lock(g_shader_mutex);
        const bool registered = g_objects.count(object) != 0;
        RTLOG_WARN("native_gpu: draw with {} shader object {:08X} : {} (words {:08X} {:08X} {:08X} {:08X} {:08X} {:08X}), {} object(s) registered",
                    object == vs ? "vertex" : "pixel", object, registered ? "created but microcode not in the cache" : "never created through the hooked Create*Shader",
                    RT_LOAD_U32(object), RT_LOAD_U32(object + 4), RT_LOAD_U32(object + 8), RT_LOAD_U32(object + 12),
                    RT_LOAD_U32(object + 16), RT_LOAD_U32(object + 20), g_objects.size());
        std::string dump;
        for (uint32_t off = 0; off <= 1024; off += 4) {
          if ((RT_LOAD_U32(object + off) & 0xFFFFFFEE) == 0x102A1100) {
            RTLOG_WARN("native_gpu: object {:08X} holds a shader container at +{}, physical pointer {:08X}", object, off,
                        ShaderPhysicalPart(base, object, off));
            break;
          }
        }
        for (uint32_t i = 0; i < 48; ++i) {
          char word[16];
          std::snprintf(word, sizeof(word), "%08X%s", uint32_t(RT_LOAD_U32(object + 4 * i)), i % 8 == 7 ? "\n  " : " ");
          dump += word;
        }
        RTLOG_WARN("native_gpu: object {:08X} (48 words) :\n  {}", object, dump);
      }
    }
  }
  call.vs_physical = base + RT_LOAD_U32(vs + xd_profile::kShader_physical_ptr);
  call.vs_physical_size = vertex.physical_size;
  call.has_scissor = xenos::EffectiveScissor(RecordedState(state_offset), call.scissor);
  DeferredCall deferred{DeferredCall::Kind::kDraw, state_offset, call, {}, {}};
  xd_front::Arena& arena = g_cur->recording.arena;
  if (call.inline_vertices) {
    deferred.inline_vertices = arena.size();
    arena.insert(arena.end(), call.inline_vertices, call.inline_vertices + call.inline_size);
  }
  if (call.inline_indices) {
    deferred.inline_indices = arena.size();
    arena.insert(arena.end(), call.inline_indices, call.inline_indices + call.indices_size);
  }
  if (call.vs_physical && call.vs_physical_size) {
    deferred.vs_physical = arena.size();
    arena.insert(arena.end(), call.vs_physical, call.vs_physical + call.vs_physical_size);
    const std::vector<uint8_t>& microcode = g_cur->inline_microcode;
    if (g_cur->inline_vs == vs && !microcode.empty() && vertex.microcode_offset + microcode.size() <= call.vs_physical_size) {
      std::copy(microcode.begin(), microcode.end(), arena.begin() + deferred.vs_physical + vertex.microcode_offset);
    }
  }
  // Memexport par le D3D (BeginExport) : particules simulees sur le GPU de Trials HD (flammes d'echappement, cercle de feu).
  deferred.exports_memory = deferred.late_exports = vertex.exports || pixel.exports;
  g_cur->recording.calls.push_back(deferred);
}

// Pages engagees [lo, hi) de l'allocation qui finit par `end` ; rend le debut des 64 derniers Ko a lire, 0 si `end` n'est pas engage.
uint32_t StreamStart(uint32_t end, uint32_t& lo, uint32_t& hi) {
  runtime::memory::HeapAllocationInfo info{}, first{};
  runtime::memory::BaseHeap* heap = g_memory->LookupHeap(end - 4);
  lo = hi = 0;
  if (!heap || !heap->QueryRegionInfo(end - 4, &info) || !(info.state & runtime::memory::kMemoryAllocationCommit)) return 0;
  const uint32_t page = heap->page_size() - 1;   // region_size compte depuis le debut de la page demandee
  uint32_t start = std::max(info.allocation_base, end - std::min(end, 64u << 10));
  // une allocation peut n'etre engagee que par morceaux : la region interrogee depuis `start` doit atteindre `end`
  if (!heap->QueryRegionInfo(start, &first) || !(first.state & runtime::memory::kMemoryAllocationCommit) || (start & ~page) + first.region_size < end)
    start = (end - 4) & ~page;
  lo = start;
  hi = ((end - 4) & ~page) + info.region_size;
  return start;
}

// Lit ce que le D3D a ajoute au tampon de commandes depuis l'appel precedent et retient la version du shader de sommets lie que le GPU aurait
// chargee : l'objet du jeu ou une copie corrigee mise en ligne dans le flux (gpu_stream.h).
void TrackVertexShaderLoad(uint8_t* base, uint32_t device, uint32_t vs) {
  constexpr uint32_t kCommand_cursor = 48;   // dernier mot ecrit : meme place dans les XDK 4802, 11775 et celle de Trials HD (mesure)
  const uint32_t end = RT_LOAD_U32(device + kCommand_cursor) + 4;
  uint32_t start = g_cur->stream_end;
  if (end < 0x10000 || end >= 0xF0000000u || (end & 3)) return;
  g_cur->stream_end = end;
  if (g_cur->inline_vs != vs) {   // un autre shader a ete lie : le D3D recharge toujours celui-ci
    g_cur->inline_vs = 0;
    g_cur->inline_microcode.clear();
  }
  if (!vs) return;
  if (!start || end < start || end - start > (4u << 20) || start < g_cur->stream_lo || end > g_cur->stream_hi) {
    // premier appel, anneau revenu a son debut ou autre tampon : la fin du flux, sans sortir des pages engagees de l'allocation
    const uint32_t from = StreamStart(end, g_cur->stream_lo, g_cur->stream_hi);
    if (!from) return;
    const bool same = start && start <= end && end - start <= (4u << 20) && start >= g_cur->stream_lo;   // l'allocation a grandi
    start = same ? start : from;
  }
  const ShaderObject shader = FindShaderObject(vs);
  const uint32_t code = RT_LOAD_U32(vs + xd_profile::kShader_physical_ptr) + shader.microcode_offset;
  const ngpu::VertexShaderLoad load =
      ngpu::LastVertexShaderLoad(g_memory->TranslateVirtual<const uint8_t*>(start), (end - start) / 4, g_memory->GetPhysicalAddress(code),
                                 shader.microcode_dwords, g_memory->TranslateVirtual<const uint8_t*>(code));
  if (load.kind == ngpu::VertexShaderLoad::Kind::kNone) return;   // pas recharge : la version precedente reste en place
  g_cur->inline_vs = 0;
  g_cur->inline_microcode.clear();
  if (load.kind != ngpu::VertexShaderLoad::Kind::kInline) return;
  g_cur->inline_vs = vs;
  g_cur->inline_microcode.assign(load.microcode, load.microcode + 4 * size_t(shader.microcode_dwords));
  static std::set<uint64_t> seen;   // sous g_rec_mutex
  if (seen.size() < 32 && seen.insert(shader.key).second)
    RTLOG_INFO("native_gpu: vs {:016X} charge en ligne dans le flux (microcode corrige par le D3D, {} mots)", shader.key, shader.microcode_dwords);
}

// Un effacement D3D vise jusqu'a quatre cibles (bits 0-3) : celles qui sont liees, que D3D reflete dans RB_COLOR_MASK (4 bits par
// cible) ; RB_COLOR1..3_INFO garde la valeur du dernier SetRenderTarget et ne dit rien. Un appel du noyau = une cible couleur.
void RecordClear(uint8_t* base, ng::ClearCall call) {
  const size_t snapshot = SnapshotState(base);
  const uint32_t mask = RecordedState(snapshot).Reg(xenos::reg::RB_COLOR_MASK);
  const uint32_t targets = call.flags & 0xF;
  if (!(targets & 1)) call.flags &= ~0xFu;
  if (call.flags) g_cur->recording.calls.push_back({DeferredCall::Kind::kClear, snapshot, {}, call, {}});
  call.flags = 0xF;
  for (uint32_t t = 1; t < 4; ++t) {
    if (!((targets >> t) & 1) || !((mask >> (4 * t)) & 0xF)) continue;
    call.color_target = t;
    g_cur->recording.calls.push_back({DeferredCall::Kind::kClear, snapshot, {}, call, {}});
  }
}

void CloseInlineDraw(uint8_t* base) {
  InlineDraw& inl = g_cur->inl;
  if (!inl.open) return;
  inl.open = false;
  if (!inl.vertices) return;
  ng::DrawCall call;
  call.color_targets = 0;   // comme les dessins sur tampons
  call.primitive = inl.primitive;
  call.count = inl.count;
  call.inline_vertices = base + inl.vertices;
  call.inline_size = inl.count * inl.stride;
  call.tile = inl.tile;
  if (inl.indices) {   // dessin indexe : `count` = sommets, `index_count` = indices
    call.count = inl.index_count;
    call.base_vertex = inl.base_vertex;
    call.indices_32bit = inl.indices_32bit;
    call.indices_size = inl.index_count * (inl.indices_32bit ? 4 : 2);
    call.inline_indices = base + inl.indices;
  }
  RecordDraw(base, call, inl.state, inl.vs, inl.ps);
}
}  // namespace

void XdFrontOnCall(uint32_t function, const PPCContext& before, uint32_t result, uint8_t* base) {
  using namespace xd_profile;
  const uint32_t device = before.r3.u32;   // seules des methodes du peripherique retrouvees a haute confiance sont crochetees
  if (XdFrontPm4Mode()) {   // le dessin vient du flux de commandes (pm4_gpu.cpp)
    // Reste a designer le peripherique d'enregistrement de la NUI, etat de depart de ses tampons (XdFrontCanonicalState).
    if (function == k_Resolve || function == k_ResolveInner) {
      std::lock_guard<std::mutex> lock(g_rec_mutex);
      if (g_command_buffer_devices.count(device)) ++Rec(device).resolves;
    }
    return;
  }
  if (!g_renderer) return;
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  if (!g_recs.count(device)) {
    // Capture : deux appels de suite du meme fil avec le meme pointeur plausible.
    if (!PlausibleDevice(base, device) || device != t_device_candidate) {
      t_device_candidate = device;
      return;
    }
    RTLOG_INFO("native_gpu: D3DDevice captured at {:08X}{}, lr {:08X}", device,
                g_recs.empty() ? "" : " (another device, recorded on its own)", uint32_t(before.lr));
  }
  g_cur = &Rec(device);
  // Borne memoire : un peripherique dont personne n'emporte l'enregistrement (aucun Swap de longtemps) perd le plus ancien.
  if (g_cur->recording.arena.size() > (size_t(256) << 20) && !g_cur->inl.open) {
    if (++g_cur->dropped <= 3) RTLOG_WARN("native_gpu: device {:08X} : 256 MB recorded without a Swap, dropped", device);
    g_cur->recording = Frame{};
  }
  FlushPendingConstants(base);
  if (function != k_EndVertices) CloseInlineDraw(base);
  if (DrawStackFilter() && function != k_EndVertices) CaptureDrawStack(base, before);
  const uint32_t vs = RT_LOAD_U32(device + Layout().vertex_shader);
  const uint32_t ps = RT_LOAD_U32(device + Layout().pixel_shader);
  g_diag_device = device;
  if (Trace()) {
    static uint32_t traced = 0;
    if (traced++ < 400) {
      RTLOG_INFO("native_gpu trace: call {} device {:08X} r4 {:08X} r5 {:08X} r6 {:08X} r7 {:08X} result {:08X} vs {:08X} ps {:08X} constant sets {}",
                  function, device, before.r4.u32, before.r5.u32, before.r6.u32, before.r7.u32, result, vs, ps, g_cur->constant_sets);
    }
  }
  // Tampon de commandes en cours d'enregistrement : la console n'execute rien ici, mais a chaque RunCommandBufferAsync (nui_front.cpp).
  // Reserve aux peripheriques sans Swap (NUI) : le travail d'un tampon rejoue ne rejoint pas l'image de l'affichage.
  if (!g_cur->swaps && g_command_buffer_devices.count(device)) {
    if (function == k_Resolve || function == k_ResolveInner) ++g_cur->resolves;   // designe l'etat de depart des tampons (XdFrontCanonicalState)
    return;
  }
  TrackVertexShaderLoad(base, device, vs);
  switch (function) {
    case k_BeginVertices:  // (device, prim, count, stride) -> pointeur de sommets
      g_cur->inl = {true, SnapshotState(base), result, before.r4.u32, before.r5.u32, before.r6.u32, vs, ps};
      g_cur->inl.tile = CurrentTile(base);
      break;
    case k_BeginIndexedVertices: {  // (device, prim, base vertex, nb sommets, nb indices, drapeaux, pas en octets, &indices ; pile+84 = &sommets)
      // Comme BeginVertices : le DRAW_INDX est deja emis, le jeu ecrit sommets et indices ensuite (pointeurs rendus par memoire).
      const uint32_t index_slot = before.r10.u32, vertex_slot = RT_LOAD_U32(before.r1.u32 + 84);
      if (result != 0 || !index_slot || !vertex_slot) break;
      g_cur->inl = {true, SnapshotState(base), RT_LOAD_U32(vertex_slot), before.r4.u32, before.r6.u32, before.r9.u32, vs, ps,
                    RT_LOAD_U32(index_slot), before.r7.u32, before.r5.u32, (before.r8.u32 & 4) != 0};
      g_cur->inl.tile = CurrentTile(base);
      break;
    }
    case k_EndVertices:  // (device)
      CloseInlineDraw(base);
      break;
    case k_DrawIndexedVertices:  // (device, prim, base vertex, start index, count)
    case k_DrawVertices: {       // (device, prim, start vertex, count)
      ng::DrawCall call;
      if (function == k_DrawIndexedVertices) {
        call.primitive = before.r4.u32;
        const bool base_arg = kDraw_indexed_base_arg;   // sans lui (device, prim, start index, count), sommet de base nul
        call.base_vertex = base_arg ? before.r5.u32 : 0;
        call.start = base_arg ? before.r6.u32 : before.r5.u32;
        call.count = base_arg ? before.r7.u32 : before.r6.u32;
        // Objet tampon d'indices : +0 bit 31 = indices 32 bits, +24 donnees, +28 taille.
        const uint32_t indices = RT_LOAD_U32(device + Layout().index_buffer);
        if (!indices) break;
        call.indices_32bit = RT_LOAD_U32(indices) >> 31;
        call.indices_address = g_memory->GetPhysicalAddress(RT_LOAD_U32(indices + 24));
        call.indices_size = RT_LOAD_U32(indices + 28);
      } else {
        call.primitive = before.r4.u32;
        call.start = before.r5.u32;
        call.count = before.r6.u32;
      }
      call.color_targets = 0;   // plusieurs cibles a la fois si le pixel shader les ecrit
      call.tile = CurrentTile(base);
      RecordDraw(base, call, SnapshotState(base), vs, ps);
      break;
    }
    case k_Clear: {  // (device, flags, rect, color)
      ng::ClearCall call;
      call.flags = before.r4.u32;
      call.has_rect = ReadRect(base, before.r5.u32, call.rect);
      ReadColor(base, before.r6.u32, call.color);
      call.depth = float(before.f1.f64);
      call.stencil = before.r7.u32;
      RecordClear(base, call);
      break;
    }
    case k_BeginTiling: {  // (device, flags, count, tile rects, clear color, ...) : rendu sans tuiles, un effacement de toutes
      if (!before.r6.u32 || !before.r5.u32) break;
      g_cur->recording.tiled |= before.r5.u32 > 1;
      ng::ClearCall call;
      call.flags = 0x30;
      call.stencil = before.r8.u32;
      call.has_rect = true;
      call.rect[0] = call.rect[1] = INT32_MAX;
      call.rect[2] = call.rect[3] = INT32_MIN;
      for (uint32_t t = 0; t < before.r5.u32; ++t) {
        int32_t rect[4];
        ReadRect(base, before.r6.u32 + 16 * t, rect);
        for (int c = 0; c < 4; ++c) call.rect[c] = c < 2 ? std::min(call.rect[c], rect[c]) : std::max(call.rect[c], rect[c]);
      }
      if (before.r7.u32) {
        call.flags |= 0xF;
        ReadColor(base, before.r7.u32, call.color);
      }
      call.depth = float(before.f1.f64);
      RecordClear(base, call);
      break;
    }
    case k_ResolveInner:  // meme appel, disposition interne : r6 = r7 = 0, texture r8, point de destination r9
    case k_Resolve: {     // (device, flags, source rect, texture, dest point, ...)
      ng::ResolveCall call;
      call.flags = before.r4.u32;
      call.color_target = call.flags & 4 ? 0 : call.flags & 3;   // D3DRESOLVE_RENDERTARGET0..3, 4 = profondeur
      call.has_rect = ReadRect(base, before.r5.u32, call.rect);
      // Disposition de l'enveloppe publique : texture r6, point de destination r7. Disposition interne (XDK 2.0.11775, qui est celle
      // que le jeu appelle le plus souvent) : r6 = r7 = 0, texture r8, point r9.
      const uint32_t dest_point = function == k_ResolveInner ? before.r9.u32 : before.r7.u32;
      if (dest_point) {
        call.has_dest_point = true;
        call.dest_x = int32_t(RT_LOAD_U32(dest_point));
        call.dest_y = int32_t(RT_LOAD_U32(dest_point + 4));
      }
      call.clear_depth = float(before.f1.f64);
      call.tiled = g_cur->recording.tiled;
      call.tile = CurrentTile(base);
      ++g_cur->resolves;
      const size_t snapshot = SnapshotState(base);
      g_cur->recording.calls.push_back({DeferredCall::Kind::kResolve, snapshot, {}, {}, call});
      // Texture de destination (r8 en disposition interne, r6 sinon) : sa constante de fetch (+28 de l'objet D3D) donne l'endianness
      // des donnees ecrites en memoire invitee, utile a la relecture des Resolve de la NUI (XdFrontOnInsertCallback).
      const uint32_t tex = function == k_ResolveInner ? before.r8.u32 : before.r6.u32;
      g_cur->recording.calls.back().lr = uint32_t(before.lr);
      if (tex > 0x10000 && tex < 0xF0000000u && (RT_LOAD_U32(tex + 28) & 3) == 2) {
        const uint32_t fetch1 = RT_LOAD_U32(tex + 32);
        g_cur->recording.calls.back().resolve_endian = (fetch1 >> 6) & 3;
        g_cur->recording.calls.back().resolve_bpp = GuestBytesPerPixel(fetch1 & 0x3F);
        ng::ResolveCall& resolve = g_cur->recording.calls.back().resolve;
        resolve.dest_format = fetch1 & 0x3F;
        if (static const bool audit = std::getenv("DASH_NGPU_AUDIT") != nullptr; audit) {  // destinations autres que le niveau 0 d'une 2D simple
          const uint32_t dimension = (RT_LOAD_U32(tex + 48) >> 9) & 3, max_level = (RT_LOAD_U32(tex + 44) >> 6) & 0xF;
          const uint32_t base_reg = RecordedState(snapshot).Reg(0x2319);
          static std::map<std::array<uint32_t, 6>, uint32_t> seen;
          const std::array<uint32_t, 6> what{dimension, fetch1 & 0x3F, max_level, before.r8.u32, before.r9.u32, fetch1 & 0xFFFFF000};
          if ((dimension != 1 || max_level || ((fetch1 >> 10) & 1)) && ++seen[what] == 1 && seen.size() < 200)
            RTLOG_INFO("[audit-resolve] dimension {} stacked {} format {} mips {} size {:08X} args r7 {:08X} r8 {:08X} r9 {:08X} r10 {:08X} base {:08X} reg {:08X} mip base {:08X}",
                       dimension, (fetch1 >> 10) & 1, fetch1 & 0x3F, max_level, RT_LOAD_U32(tex + 36), before.r7.u32, before.r8.u32, before.r9.u32, before.r10.u32, fetch1 & 0xFFFFF000, base_reg,
                       RT_LOAD_U32(tex + 48) & 0xFFFFF000);
        }
        resolve.dest_signed = ((RT_LOAD_U32(tex + 28) >> 2) & 0xF) == 5;   // signes de x et y (2 bits chacun, 1 = signe)
        const uint32_t fetch3 = RT_LOAD_U32(tex + 40);
        resolve.dest_exp_adjust = int32_t(fetch3 << 13) >> 26;
        resolve.dest_swap_rb = ((fetch3 >> 1) & 7) == 2 && ((fetch3 >> 7) & 7) == 0;
        // Le D3D de Trials HD (XDK 2.0.8276) vise la tuile du point de destination en avancant RB_COPY_DEST_BASE et en reduisant la hauteur,
        // et le point reste dans l'appel : ajoute une seconde fois, les cascades 2 et 3 de son atlas d'ombres (512x1536) tombaient hors de
        // la texture lue (ombres fausses au loin). Reconnu seulement si la base du registre est exactement celle de la texture plus la tuile.
        // Same for a cube face, an array layer, a 3D slice or a mip level, whose address is found from the register (resolve_target.h).
        const int32_t dx = call.has_dest_point ? call.dest_x - (call.has_rect ? call.rect[0] : 0) : 0;
        const int32_t dy = call.has_dest_point ? call.dest_y - (call.has_rect ? call.rect[1] : 0) : 0;
        {
          const xenos::DeviceState state = RecordedState(snapshot);
          const uint32_t pitch = ((state.Reg(0x231A) & 0x3FFF) + 31) & ~31u;
          const bool counted = dx >= 0 && dy >= 0 && dx % 32 == 0 && dy % 32 == 0;
          const uint32_t offset = counted ? (uint32_t(dy) * pitch + uint32_t(dx) * 32) * g_cur->recording.calls.back().resolve_bpp : 0;
          uint32_t words[6];
          for (uint32_t w = 0; w < 6; ++w) words[w] = RT_LOAD_U32(tex + 28 + 4 * w);
          xenos::TextureFetch fetch = xenos::DecodeTextureWords(words);
          fetch.address = xenos::PhysicalTextureAddress(fetch.address);
          if (fetch.mip_address) fetch.mip_address = xenos::PhysicalTextureAddress(fetch.mip_address);
          // Level and slice: r8, r9 of the public call; r10 and the stack of the caller for the inner one. Only a hint.
          const bool inner = function == k_ResolveInner;
          const xenos::ResolveTarget target =
              xenos::FindResolveTarget(fetch, state.Reg(0x2319), offset, state.Reg(0x231B), inner ? before.r10.u32 : before.r8.u32,
                                       inner ? RT_LOAD_U32(before.r1.u32 + 84) : before.r9.u32);
          if (target.found && target.offset) {
            resolve.dest_base_offset = target.offset;
            resolve.dest_base_rows = uint32_t(dy);
          }
          if (target.found && (target.level || fetch.stacked || fetch.dimension == 2 || fetch.dimension == 3)) {
            resolve.dest_width = target.width;
            resolve.dest_height = target.height;
            if (fetch.dimension == 2) resolve.dest_slice = (target.slice & 7) + 1;
            resolve.dest_group_bytes = target.group_bytes;
          }
        }
        // Tile below the first copied to the top of the texture (Crackdown: two tiles of 1280x484 and 1280x240 into one 1280x484 texture, then
        // one quad per tile): D3D moves RB_COPY_DEST_BASE up by the lines above the tile. Same check on the register.
        if (call.tile > 0 && dx == 0 && dy < 0 && dy % 32 == 0) {
          const xenos::DeviceState state = RecordedState(snapshot);
          const uint32_t pitch = ((state.Reg(0x231A) & 0x3FFF) + 31) & ~31u;
          const uint32_t offset = uint32_t(dy) * pitch * g_cur->recording.calls.back().resolve_bpp;
          const uint32_t texture = fetch1 & 0xFFFFF000;
          const uint32_t physical = (texture & 0x1FFFFFFF) + (texture >= 0xE0000000u ? 0x1000 : 0);
          if (offset && (state.Reg(0x2319) & 0xFFFFF000) - offset == physical) {
            resolve.dest_base_offset = offset;
            resolve.tile_height = ((RT_LOAD_U32(tex + 36) >> 13) & 0x1FFF) + 1;
          }
        }
      }
      if (!(call.flags & 4)) {
        g_cur->recording.front_buffer = RecordedState(snapshot).Reg(0x2319);  // RB_COPY_DEST_BASE
      }
      break;
    }
    default:
      break;
  }
}

namespace {
thread_local int t_resolve_nest = 0;
}
void XdFrontResolveNest(int delta) { t_resolve_nest += delta; }
bool XdFrontResolveNested() { return t_resolve_nest > 0; }

void XdFrontOnSwap(uint8_t* base, uint32_t device) {
  if (!g_renderer) return;
  // Cadence du titre, avant le retour PM4 (sert aussi a XdFrontPm4Swap) ; cadence console connue (recipe.toml) prioritaire.
  if (xd_profile::kConsoleFps > 0) ngpu::g_title_fps.store(xd_profile::kConsoleFps, std::memory_order_relaxed);
  else ngpu::NotePresentInterval(base, device, xd_profile::kPresentIntervalOffset);
  if (XdFrontPm4Mode()) return;   // l'image vient du paquet de swap du flux (XdFrontPm4Swap)
  Frame frame;
  {
    std::lock_guard<std::mutex> lock(g_rec_mutex);
    auto it = g_recs.find(device);
    if (it == g_recs.end()) return;   // peripherique jamais capture : rien d'enregistre
    DeviceRec& rec = *it->second;
    g_cur = &rec;
    FlushPendingConstants(base);
    CloseInlineDraw(base);
    if (!rec.swaps) {
      rec.swaps = true;
      RTLOG_INFO("native_gpu: device {:08X} presents (Swap)", device);
    }
    if (Trace()) {
      static uint32_t swaps = 0;
      static size_t last_calls = size_t(-1);
      if (rec.recording.calls.size() != last_calls && swaps++ < 3000) {
        last_calls = rec.recording.calls.size();
        size_t kinds[5] = {};
        for (const DeferredCall& recorded : rec.recording.calls) ++kinds[size_t(recorded.kind)];
        RTLOG_INFO("native_gpu trace: swap {} : {} calls recorded ({} draws, {} clears, {} resolves), device {:08X}, front buffer {:08X}",
                    swaps, rec.recording.calls.size(), kinds[0], kinds[1], kinds[2], device, rec.recording.front_buffer);
      }
    }
    frame = std::move(rec.recording);
    rec.recording = NextFrame(frame);
    // Ce que les peripheriques sans Swap (NUI) ont enregistre depuis : rendu avant l'image, comme le GPU l'aurait execute entre-temps.
    // Un dessin en ligne encore ouvert (sommets en cours d'ecriture par l'autre fil) garde son enregistrement jusqu'au Swap suivant.
    for (auto& [other_device, other] : g_recs) {
      if (other->swaps || other->recording.calls.empty() || other->inl.open) continue;
      frame.before.push_back(std::move(other->recording));
      other->recording = NextFrame(frame.before.back());
    }
  }
  ngpu::NullGpuAttach(device, base);
  struct Pacing { uint8_t* base; uint32_t device; } pacing{base, device};
  ngpu::PaceSwap([](void* p, std::chrono::steady_clock::time_point deadline) {
    XdFrontNuiWhilePacing(static_cast<Pacing*>(p)->base, static_cast<Pacing*>(p)->device, deadline);
  }, &pacing);
  const auto swap_start = std::chrono::steady_clock::now();
  static auto stats_start = swap_start;
  static uint32_t stats_frames = 0;
  ++stats_frames;
  const int32_t stats_seconds = RTCVAR_GET(native_gpu_stats_seconds);
  const auto elapsed = swap_start - stats_start;
  if (stats_seconds > 0 && elapsed >= std::chrono::seconds(stats_seconds)) {
    const double seconds = std::chrono::duration<double>(elapsed).count();
    RTLOG_INFO("native_gpu: {:.1f} FPS, {:.1f} ms/frame on the renderer thread", stats_frames / seconds,
                std::chrono::duration<double, std::milli>(g_thread_time).count() / stats_frames);
    g_thread_time = {};
    stats_start = swap_start;
    stats_frames = 0;
  }
  // Confie l'image des que le fil de rendu a pris la precedente (au plus une image en attente derriere celle en cours).
  {
    std::unique_lock<std::mutex> lock(g_queue_mutex);
    g_queue_cv.wait(lock, [] { return !g_queued.has_value(); });
    g_queued = std::move(frame);
  }
  g_queue_cv.notify_all();
}

// InsertCallback(device, type, fonction, contexte) : sur la console le rappel est execute quand le GPU atteint ce point du flux de
// commandes, donc apres tout le travail soumis avant lui (un seul GPU pour tous les peripheriques) et l'ecriture de ses Resolve en
// memoire. Ce travail (celui du peripherique appelant et celui des peripheriques sans Swap, NUI) est donc rendu ici, ses Resolve relus
// en memoire invitee, avant que le rappel soit mis en file (null_gpu.cpp) ; le fil appelant attend la fin. Si le peripherique
// appelant est celui de l'affichage, l'image en cours est rendue en deux parties (le reste au Swap), les cibles de rendu persistant
// d'une partie a l'autre. Kinect Adventures! insere ses rappels NUI (sub_82D24290) sur le peripherique d'affichage juste apres le
// Swap : rien a rendre, aucune attente, tant que sa NUI n'emet pas de travail GPU.
// Ce rendu synchrone (attente du GPU + relecture CPU de chaque Resolve) ne sert qu'a la NUI. Un jeu sans NUI qui insere un rappel
// sur son peripherique d'affichage (signal de fin de tuilage, a chaque image) garde son travail dans l'image en cours : ses petits
// Resolve sont relus sans attente (QueueD3dReadback).
// D3DQuery::Issue : la borne prend sa place parmi les dessins. Faux si rien n'enregistre ce peripherique.
bool XdFrontRecordQuery(uint8_t* base, uint32_t device, uint32_t query, bool begin, uint64_t id) {
  if (!g_renderer) return false;
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  const auto it = g_recs.find(device);
  if (it == g_recs.end() || !it->second->swaps) return false;   // jamais emporte par un Swap : la reponse n'arriverait pas
  g_cur = it->second.get();
  FlushPendingConstants(base);
  CloseInlineDraw(base);
  DeferredCall call{begin ? DeferredCall::Kind::kQueryBegin : DeferredCall::Kind::kQueryEnd, 0, {}, {}, {}};
  call.query = query;
  call.query_id = id;
  g_cur->recording.calls.push_back(call);
  return true;
}
uint8_t* XdFrontPhysical(uint32_t address) { return g_memory ? g_memory->TranslatePhysical(address & 0x1FFFFFFF) : nullptr; }
void XdFrontWakeRenderer() {
  { std::lock_guard<std::mutex> lock(g_queue_mutex); }
  g_queue_cv.notify_all();
}

void XdFrontCommandBufferRecording(uint32_t device, bool recording) {
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  if (recording) g_command_buffer_devices.insert(device);
  else g_command_buffer_devices.erase(device);
}

// RunCommandBuffer(device, tampon, selecteur), forme synchrone : tampons precompiles que le jeu charge avec ses donnees (decor de Crackdown :
// 826C3750, un tampon par bloc de ville). Ils ne passent par aucune fonction de dessin : leurs paquets sont lus ici, depuis l'etat courant du
// peripherique, et chaque DRAW_INDX rejoint l'image en cours. D3D reemet ensuite lui-meme les registres que le tampon a changes.
// DASH_NGPU_NUICMDLOG=1 : bilan toutes les 2 000 executions.
namespace {
class RecordHost final : public ng::nui::Host {
 public:
  ng::Renderer& renderer() override { return *g_renderer; }
  uint8_t* Translate(uint32_t physical) override { return g_memory->TranslatePhysical(physical); }
  void Written(uint32_t, uint32_t) override {}
  bool records_only() const override { return true; }
  bool segment_address_first() const override { return true; }
  bool FindShader(bool vertex, uint32_t address, uint32_t dwords, ng::nui::ShaderRef& out) override {
    if (!dwords || dwords > 8192) return false;
    const uint8_t* ucode = Translate(address & 0x1FFFFFFF);
    const uint32_t bytes = dwords * 4;
    const auto [it, fresh] = shaders_.try_emplace(XXH3_64bits(ucode, bytes));
    Shader& shader = it->second;
    if (fresh || !shader.known) {   // inconnu : le conteneur du jeu a pu etre cree entre-temps
      shader.key = XdFrontShaderKey(ucode, dwords, vertex, &shader.known);
      const uint8_t* container = FindShaderContainer(shader.key);
      if (!container) XdFrontRegisterSyntheticShader(shader.key, vertex, ngpu::BuildContainer(vertex, ucode, dwords));
      else if (vertex) shader.offset = xenos::LoadBE32(container + xenos::LoadBE32(container + 0x18));
    }
    if (!shader.known) return false;
    out.key = shader.key;
    if (vertex) {   // partie physique lue par le moteur : constantes litterales (posees par le tampon) puis le microcode charge
      Frame& recording = g_cur->recording;
      if (shader.serial != recording.serial) {   // une copie par image, commune a ses dessins
        shader.serial = recording.serial;
        shader.physical_at = recording.arena.size();
        recording.arena.resize(shader.physical_at + shader.offset, 0);
        recording.arena.insert(recording.arena.end(), ucode, ucode + bytes);
      }
      physical_at_ = shader.physical_at;
      out.physical = recording.arena.data() + shader.physical_at;
      out.physical_size = shader.offset + bytes;
    }
    return true;
  }
  void Draw(const ng::nui::ShaderRef& vs, const ng::nui::ShaderRef* ps, const uint8_t* state, const ng::nui::DrawParams& p) override {
    xd_front::Arena& arena = g_cur->recording.arena;
    ng::DrawCall call;
    call.vs_key = vs.key;
    call.ps_key = ps ? ps->key : 0;
    call.primitive = p.primitive;
    call.count = p.count;
    call.start = p.start;
    call.base_vertex = p.base_vertex;
    call.indices_address = p.indices_address;
    call.indices_size = p.indices_size;
    call.indices_32bit = p.indices32;
    call.window_coords_vte = true;   // comme les autres dessins du jeu (RecordDraw)
    call.vs_physical_size = vs.physical_size;
    call.has_scissor = xenos::EffectiveScissor(xenos::DeviceState{state}, call.scissor);
    for (uint64_t blocks = p.changed_blocks; blocks; blocks &= blocks - 1) {   // le recepteur part de l'etat remis au tampon
      const uint32_t at = uint32_t(std::countr_zero(blocks)) * xenos::kStateBlockSize;
      if (at < xenos::kCanonicalStateSize) g_cur->state.Write(at, state + at, xenos::kStateBlockSize);
    }
    DeferredCall deferred{DeferredCall::Kind::kDraw, g_cur->state.Commit(arena, g_cur->recording.serial), call, {}, {}};
    deferred.vs_physical = physical_at_;
    g_cur->recording.calls.push_back(deferred);
  }

 private:
  struct Shader {
    uint64_t key = 0;
    uint32_t offset = 0;   // debut du microcode dans la partie physique
    bool known = false;
    uint64_t serial = 0;       // enregistrement qui tient deja sa partie physique, a physical_at dans l'arene
    size_t physical_at = 0;
  };
  std::unordered_map<uint64_t, Shader> shaders_;   // empreinte du microcode charge -> cle du cache
  size_t physical_at_ = 0;   // celle du dernier FindShader(vertex)
};
}  // namespace

void XdFrontReplayCommandBuffer(uint8_t* base, uint32_t device, uint32_t cmdbuf, uint32_t select_hi) {
  if (!g_renderer || !cmdbuf || XdFrontPm4Mode()) return;
  std::lock_guard<std::mutex> lock(g_rec_mutex);
  if (!g_recs.count(device)) return;   // peripherique pas encore capture
  g_cur = &Rec(device);
  FlushPendingConstants(base);
  CloseInlineDraw(base);
  static std::vector<uint8_t> state;   // copie de travail : le tampon y ecrit ses registres
  UpdateState(base);
  state.assign(g_cur->state.last(), g_cur->state.last() + xenos::kCanonicalStateSize);
  static RecordHost host;
  // Execution tracee (stderr) : DASH_NGPU_NUICMDAT=n, numero de l'execution depuis le lancement.
  static const long trace_at = [] { const char* e = std::getenv("DASH_NGPU_NUICMDAT"); return e ? std::atol(e) : -1; }();
  static uint64_t runs = 0, draws = 0, skipped = 0;
  const bool trace = trace_at >= 0 && runs == uint64_t(trace_at);
  const ng::nui::RunStats s = ng::nui::ExecuteCommandBuffer(host, base, cmdbuf, select_hi, state.data(), trace);
  draws += s.draws;
  skipped += s.unknown_shader + s.immediate + s.other_mode;
  ++runs;
  static const bool verbose = [] { const char* e = std::getenv("DASH_NGPU_NUICMDLOG"); return e && e[0] != '0'; }();
  static std::set<uint32_t> reported;   // tampons dont des dessins sont sautes : dits une fois
  const bool lost = (s.unknown_shader || s.immediate || s.other_mode || !s.unknown_ops.empty()) && reported.size() < 12 && reported.insert(cmdbuf).second;
  if (runs <= 4 || lost || (verbose && runs % 2000 == 0)) {
    std::string unknown;
    for (const auto& [op, n] : s.unknown_ops) unknown += fmt::format(" op{:02X}x{}", op, n);
    RTLOG_INFO("native_gpu: tampon de commandes {:08X} rejoue (selecteur {:08X}, execution {}) : {} segments, {} dessins, {} hors selection, {} shader inconnu, "
               "{} shader interne, {} autre{} ; total {} dessins, {} sautes", cmdbuf, select_hi, runs, s.segments, s.draws, s.predicated, s.unknown_shader, s.immediate,
               s.other_mode, unknown, draws, skipped);
  }
}

void XdFrontOnInsertCallback(uint8_t* base, uint32_t device) {
  if (!g_renderer || XdFrontPm4Mode()) return;   // PM4 : le rappel vient de l'interruption du flux
  NuiJob job;
  {
    std::lock_guard<std::mutex> lock(g_rec_mutex);
    auto it = g_recs.find(device);
    if (it == g_recs.end() || (it->second->swaps && !XdNuiPresent())) return;
    g_cur = it->second.get();
    FlushPendingConstants(base);
    CloseInlineDraw(base);
    for (auto& [other_device, other] : g_recs) {
      if (other_device == device || other->swaps || other->recording.calls.empty() || other->inl.open) continue;
      job.frame.before.push_back(std::move(other->recording));
      other->recording = NextFrame(job.frame.before.back());
    }
    if (!g_cur->recording.calls.empty()) {
      const uint32_t front = g_cur->recording.front_buffer;
      job.frame.calls = std::move(g_cur->recording.calls);
      job.frame.arena = std::move(g_cur->recording.arena);
      g_cur->recording = NextFrame(job.frame);
      g_cur->recording.front_buffer = front;  // la suite de l'image garde son tampon avant (son Resolve a pu preceder le rappel)
    }
    if (job.frame.calls.empty() && job.frame.before.empty()) return;
  }
  {
    std::unique_lock<std::mutex> lock(g_queue_mutex);
    g_nui_jobs.push_back(&job);
  }
  g_queue_cv.notify_all();
  std::unique_lock<std::mutex> lock(g_queue_mutex);
  g_queue_cv.wait(lock, [&] { return job.done; });
  static std::atomic<uint64_t> jobs{0};
  if (++jobs == 1)
    RTLOG_INFO("native_gpu: InsertCallback on device {:08X} : work submitted before it rendered, resolves read back", device);
}


// ---- flux de commandes : NativeCommandSink du processeur de commandes (plugin xenos) ----
namespace {
struct SinkStats {
  std::atomic<uint64_t> draws{0}, copies{0}, swaps{0}, known_both{0}, unknown_vs{0}, unknown_ps{0}, hash_differs{0}, via_mask{0};
};
SinkStats g_sink;
std::mutex g_sink_mutex;
std::set<std::pair<uint64_t, uint64_t>> g_sink_pairs;

// Cle d'un microcode charge par le processeur de commandes : la sienne si elle est au cache (pixel shaders, shaders internes de D3D), sinon,
// pour un vertex shader, celle du conteneur du jeu dont seules les lectures de sommets different.
uint64_t SinkKey(const uint32_t* ucode, uint32_t dwords, bool vertex, bool* via_mask) {
  const std::vector<uint8_t> bytes = UcodeBytes(ucode, dwords);
  const uint64_t direct = XXH3_64bits(bytes.data(), bytes.size());
  if (Known(direct) || !vertex) return direct;
  std::lock_guard<std::mutex> lock(g_shader_mutex);
  const auto it = g_vs_masked.find(MaskedUcodeKey(bytes));
  if (it == g_vs_masked.end()) return direct;
  *via_mask = true;
  return it->second;
}

bool OnNativeCommand(const runtime::graphics::NativeCommandEvent& event, void*) {
  using Kind = runtime::graphics::NativeCommandEvent::Kind;
  if (event.kind == Kind::kSwap) {
    if (++g_sink.swaps % 40 == 1)
      RTLOG_INFO("native_gpu sink: swap #{} front {:08X} {}x{} ; draws {} copies {} ; shaders vs/ps inconnus {}/{} ; rattaches par masque {} ; hachage hote different {}",
                  g_sink.swaps.load(), event.front_buffer, event.width, event.height, g_sink.draws.load(), g_sink.copies.load(),
                  g_sink.unknown_vs.load(), g_sink.unknown_ps.load(), g_sink.via_mask.load(), g_sink.hash_differs.load());
    return false;
  }
  (event.kind == Kind::kCopy ? g_sink.copies : g_sink.draws)++;
  if (event.kind != Kind::kDraw) return false;
  bool via_mask = false;
  const uint64_t vs = event.vs_ucode ? SinkKey(event.vs_ucode, event.vs_dwords, true, &via_mask) : 0;
  const uint64_t ps = event.ps_ucode ? SinkKey(event.ps_ucode, event.ps_dwords, false, &via_mask) : 0;
  if (via_mask) ++g_sink.via_mask;
  const bool vs_known = vs && Known(vs), ps_known = ps && Known(ps);
  if (!vs_known) ++g_sink.unknown_vs;
  if (event.ps_ucode && !ps_known) ++g_sink.unknown_ps;
  if (vs_known && (!event.ps_ucode || ps_known)) ++g_sink.known_both;
    std::lock_guard<std::mutex> lock(g_sink_mutex);
  if (g_sink_pairs.size() < 400 && g_sink_pairs.emplace(vs, ps).second)
    RTLOG_INFO("native_gpu sink: draw vs {:016X}{} (hote {:016X}, {} mots) ps {:016X}{} (hote {:016X}, {} mots) prim {} count {}", vs,
                vs_known ? " connu" : " INCONNU", event.vs_hash, event.vs_dwords, ps, ps_known ? " connu" : (event.ps_ucode ? " INCONNU" : " (aucun)"),
                event.ps_hash, event.ps_dwords, event.primitive, event.count);
  return false;
}

void InstallCommandSink() {
  void* plugin = dlopen("librtgpu-xenos.so", RTLD_NOW | RTLD_NOLOAD);
  using SetSink = void (*)(runtime::graphics::NativeCommandSink, void*);
  auto set = plugin ? reinterpret_cast<SetSink>(dlsym(plugin, "rt_gpu_set_native_command_sink")) : nullptr;
  if (!set) {
    RTLOG_ERROR("native_gpu sink: plugin xenos non charge ou sans rt_gpu_set_native_command_sink ({})", dlerror());
    return;
  }
  set(OnNativeCommand, nullptr);
  RTLOG_INFO("native_gpu sink: NativeCommandSink installe");
}
}  // namespace

uint64_t XdFrontShaderKey(const uint8_t* ucode_be, uint32_t dwords, bool vertex, bool* known) {
  const uint64_t direct = XXH3_64bits(ucode_be, size_t(dwords) * 4);
  uint64_t key = direct;
  if (!Known(direct) && vertex) {
    std::lock_guard<std::mutex> lock(g_shader_mutex);
    const auto it = g_vs_masked.find(MaskedUcodeKey(std::vector<uint8_t>(ucode_be, ucode_be + size_t(dwords) * 4)));
    if (it != g_vs_masked.end()) key = it->second;
  }
  *known = Known(key);
  return key;
}

const uint8_t* XdFrontShaderContainer(uint64_t key) { return FindShaderContainer(key); }

uint64_t XdFrontMaskedShaderKey(const uint8_t* ucode_be, uint32_t dwords) {
  const uint64_t masked = MaskedUcodeKey(std::vector<uint8_t>(ucode_be, ucode_be + size_t(dwords) * 4));
  std::lock_guard<std::mutex> lock(g_shader_mutex);
  const auto it = g_vs_masked.find(masked);
  return it == g_vs_masked.end() ? 0 : it->second;
}

void XdFrontDumpNuiShader(uint64_t key, bool vertex, const std::vector<uint8_t>& container) {
  DumpMissingShader(key, !vertex, container.data(), container.size(), "nui");
}

// Etat de depart d'un tampon rejoue : l'ombre du peripherique qui l'a enregistre (sans Swap, avec des Resolve), comme le front de dashnui ;
// a defaut celle du peripherique de l'appel.
void XdFrontCanonicalState(uint8_t* base, uint32_t device, uint8_t* state) {
  {
    std::lock_guard<std::mutex> lock(g_rec_mutex);
    uint64_t resolves = 0;
    for (const auto& [address, rec] : g_recs)
      if (!rec->swaps && rec->resolves > resolves) {
        resolves = rec->resolves;
        device = address;
      }
  }
  xenos::Canonicalize(Layout(), base + device, state);
}

void XdFrontGuestWritten(uint32_t address, uint32_t size) {
  HostWrote(address, size);
  std::lock_guard<std::mutex> lock(g_nui_written_mutex);
  g_nui_written.insert(address & 0x1FFFF000);
}

void XdFrontRegisterSyntheticShader(uint64_t key, bool vertex, const std::vector<uint8_t>& container) {
  {
    std::lock_guard<std::mutex> lock(g_shader_mutex);
    if (!g_containers.emplace(key, container).second) return;   // deja vu
  }
  if (!Known(key) && !TranslateNow(key, !vertex, container)) {
    RTLOG_WARN("native_gpu: inline {} shader {:016X} not in the shader cache : synthetic container written to {}", vertex ? "vertex" : "pixel", key,
                xd_profile::kMissingShaderDir);
    DumpMissingShader(key, !vertex, container.data(), container.size());
  }
}

bool XdFrontWantsCommandSink() {
  const char* e = std::getenv("XD_GPU_SINK");
  return e && e[0] == '1';
}

// ---- source « flux de commandes » : dessins, copies et swaps lus dans l'anneau (pm4_gpu.cpp) ----
bool XdFrontPm4Mode() {
  static const bool on = [] {   // fonctions D3D non reconnues (d3d_match) ou XD_PM4=1 ; XD_PM4=0 force les crochets D3D
    const char* e = std::getenv("XD_PM4");
    return e && e[0] ? e[0] == '1' : kXdPm4Default;
  }();
  return on;
}

namespace {
Frame g_pm4_frame;   // fil du processeur de commandes seul
StateRecorder g_pm4_state;   // meme fil
uint64_t g_pm4_swaps = 0;
uint64_t g_pm4_ticket = 0;   // morceaux confies au fil de rendu
size_t g_pm4_calls = 0;      // appels de l'image dans ses morceaux precedents
// Une barriere n'est rendue au jeu qu'une fois lue la memoire des dessins qui la precedent. XD_PM4_FENCE=0 : des sa lecture (ancien comportement).
bool Pm4HeldFences() {
  static const bool on = [] { const char* e = std::getenv("XD_PM4_FENCE"); return !e || e[0] != '0'; }();
  return on;
}
constexpr size_t kPm4PartCalls = 24;   // plus petit morceau confie sans barriere (mesure : 24 et 128 equivalents)
uint32_t g_diag_fences = 0, g_diag_parts = 0;   // DASH_NGPU_DIAG
// L'image en cours d'enregistrement (ou son dernier morceau) au fil de rendu.
void Pm4HandOver(bool part) {
  Frame frame = std::move(g_pm4_frame);
  g_pm4_frame = NextFrame(frame);
  frame.part = part;
  frame.ticket = ++g_pm4_ticket;
  ++g_diag_parts;
  g_pm4_calls = part ? g_pm4_calls + frame.calls.size() : 0;
  if (g_watcher) frame.watch_stamp = g_watcher->Stamp();
  const auto block_start = std::chrono::steady_clock::now();
  std::unique_lock<std::mutex> lock(g_queue_mutex);
  g_queue_cv.wait(lock, [] { return !g_queued.has_value(); });
  if (g_diag_on) g_diag_block_us += uint64_t(MsSince(block_start) * 1000.0);
  g_queued = std::move(frame);
  lock.unlock();
  g_queue_cv.notify_all();
}
void Pm4WaitRead() {
  const auto start = std::chrono::steady_clock::now();
  std::unique_lock<std::mutex> lock(g_queue_mutex);
  g_queue_cv.wait(lock, [] { return g_pm4_read >= g_pm4_ticket; });
  if (g_diag_on) g_diag_block_us += uint64_t(MsSince(start) * 1000.0);
}
// Image a journaliser (XD_PM4_LOGSWAP=<n>) ; XD_PM4_LOGSWAP_FILE=<fichier> : des que le fichier existe il est supprime et l'image
// suivante est journalisee (course atteinte a la main, numero d'image inconnu).
uint64_t g_pm4_log_next = ~0ull;
bool Pm4LogThisSwap() {
  static const uint64_t fixed = [] { const char* e = std::getenv("XD_PM4_LOGSWAP"); return e ? std::strtoull(e, nullptr, 10) : ~0ull; }();
  return g_pm4_swaps == fixed || g_pm4_swaps == g_pm4_log_next;
}

// Fichier de registres du GPU -> ombre canonique (octets invites) : groupes de registres, constantes (sommets 0x4000, pixels 0x4400),
// constantes de fetch (0x4800), booleens (0x4900) et boucles (0x4908). Meme correspondance que Pm4WriteReg (native_gpu/src/front_profile.cpp).
size_t Pm4Snapshot(const uint32_t* regs) {
  // Chaque plage ci-dessous est reecrite a chaque appel, le reste du tampon ne l'est jamais : il reste a zero.
  alignas(16) static uint8_t st[xenos::kCanonicalStateSize];
  const auto put = [&](uint32_t at, uint32_t first_reg, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k) ngpu::PutBe32(st + at + 4 * k, regs[first_reg + k]);
  };
  for (const xenos::RegisterGroup& g : xenos::kRegisterGroups) put(g.offset, g.first, g.count);
  put(xenos::device::kVertexConstants, 0x4000, 1024);
  put(xenos::device::kPixelConstants, 0x4400, 1024);
  put(xenos::device::kFetchConstants, 0x4800, 192);
  put(xenos::device::kVertexBoolConstants, 0x4900, 4);
  put(xenos::device::kPixelBoolConstants, 0x4904, 4);
  put(xenos::device::kVertexLoopConstants, 0x4908, 16);
  put(xenos::device::kPixelLoopConstants, 0x4918, 16);
  g_pm4_state.Write(0, st, sizeof st);
  return g_pm4_state.Commit(g_pm4_frame.arena, g_pm4_frame.serial);
}
}  // namespace

namespace {
uint64_t g_pm4_skipped = 0;   // dessins PM4 absents de l'image (shader inconnu) : une requete qui les couvre repond « visible »
}
uint64_t XdFrontPm4SkippedDraws() { return g_pm4_skipped; }
bool XdFrontPm4RecordQuery(uint32_t key, bool begin, uint64_t id) {
  if (!g_renderer) return false;
  DeferredCall call{begin ? DeferredCall::Kind::kQueryBegin : DeferredCall::Kind::kQueryEnd, 0, {}, {}, {}};
  call.query = key;
  call.query_id = id;
  g_pm4_frame.calls.push_back(call);
  return true;
}
void XdFrontPm4Draw(const Pm4Draw& d) {
  if (!g_renderer) return;
  static std::atomic<uint64_t> skipped{0}, drawn{0};
  const uint32_t mode = d.regs[0x2208] & 7;   // RB_MODECONTROL : 4 couleur + profondeur, 5 profondeur seule
  if ((mode != 4 && mode != 5) || !d.vs_key || !Known(d.vs_key) || (mode == 4 && d.ps_key && !Known(d.ps_key))) {
    static std::mutex pair_mu; static std::set<std::tuple<uint64_t, uint64_t, uint32_t>> pairs;
    {
      std::lock_guard<std::mutex> lk(pair_mu);
      if (pairs.size() < 60 && pairs.emplace(d.vs_key, d.ps_key, mode).second)
        RTLOG_INFO("native_gpu pm4: dessin ignore : mode {} vs {:016X} ({}) ps {:016X} ({})", mode, d.vs_key, d.vs_key && Known(d.vs_key) ? "connu" : "absent du cache", d.ps_key,
                    d.ps_key && Known(d.ps_key) ? "connu" : "absent du cache");
    }
    ++g_pm4_skipped;
    if (++skipped % 20000 == 1) RTLOG_INFO("native_gpu pm4: draw skipped (mode {}, vs {:016X}, ps {:016X}) : {} skipped, {} drawn", mode, d.vs_key, d.ps_key, skipped.load(), drawn.load());
    return;
  }
  if (Pm4LogThisSwap()) {   // diagnostic : etat de chaque dessin de l'image demandee
    const uint32_t* r = d.regs;
    RTLOG_INFO("pm4draw prim {} n {} dma {} vs {:08X} ps {:08X} surf {:08X} col {:08X} mask {:08X} woff {:08X} wscTL {:08X} BR {:08X} sscTL {:08X} BR {:08X} vte {:08X} vp {:08X} {:08X} {:08X} {:08X} clip {:08X} mode {} depth {:08X} zctl {:08X}",
                d.initiator & 0x3F, d.initiator >> 16, d.dma, uint32_t(d.vs_key), uint32_t(d.ps_key), r[0x2000], r[0x2001], r[0x2104], r[0x2080], r[0x2081], r[0x2082], r[0x200E], r[0x200F], r[0x2206],
                r[0x210F], r[0x2110], r[0x2111], r[0x2112], r[0x2201], mode, r[0x2002], r[0x2200]);
    for (uint32_t k = 0; k < 4; ++k) {
      const uint32_t* f = r + 0x4800 + 6 * k;
      if (f[0] || f[1]) RTLOG_INFO("  fetch {} : {:08X} {:08X} {:08X} {:08X} {:08X} {:08X}", k, f[0], f[1], f[2], f[3], f[4], f[5]);
    }
  }
  ng::DrawCall call;
  call.primitive = d.initiator & 0x3F;
  call.count = d.initiator >> 16;
  call.vs_key = d.vs_key;
  call.ps_key = mode == 4 ? d.ps_key : 0;
  call.keep_edram_color = true;
  call.honor_vte = true;   // frontal PM4 : surfaces sans echelle de scene, PA_CL_VTE_CNTL respecte
  // PA_SC_WINDOW_SCISSOR (Trials HD: one quad per light and per 80x48 screen tile, cut by it only). The draws ignore
  // PA_SC_WINDOW_OFFSET: a rectangle given in surface coordinates (TL bit 31) is brought back to screen coordinates.
  if (const uint32_t tl = d.regs[0x2081], br = d.regs[0x2082]; tl || br) {
    const uint32_t offset = d.regs[0x2080];
    const int32_t ox = (tl >> 31) ? int32_t(offset << 17) >> 17 : 0, oy = (tl >> 31) ? int32_t(offset << 1) >> 17 : 0;
    call.has_scissor = true;
    call.scissor[0] = int32_t(tl & 0x7FFF) - ox;
    call.scissor[1] = int32_t((tl >> 16) & 0x7FFF) - oy;
    call.scissor[2] = int32_t(br & 0x7FFF) - ox;
    call.scissor[3] = int32_t((br >> 16) & 0x7FFF) - oy;
  }
  call.color_targets = 1;
  const uint32_t color_mask = d.regs[0x2104];
  for (uint32_t t = 1; t < 4; ++t)
    if ((color_mask >> (4 * t)) & 0xF) call.color_targets = t + 1;
  if (d.dma) {
    call.base_vertex = d.regs[0x2102];   // VGT_INDX_OFFSET
    call.indices_32bit = (d.initiator >> 11) & 1;
    call.indices_address = d.index_address & 0x1FFFFFFF;
    call.indices_size = d.index_bytes;
  } else {
    call.start = d.regs[0x2102];
  }
  // Partie physique du VS telle que le renderer la lit : `microcode_offset` octets (constantes litterales) puis le microcode charge.
  uint32_t microcode_offset = 0;
  if (const uint8_t* container = FindShaderContainer(d.vs_key)) microcode_offset = xenos::LoadBE32(container + xenos::LoadBE32(container + 0x18));
  xd_front::Arena& arena = g_pm4_frame.arena;
  DeferredCall deferred{DeferredCall::Kind::kDraw, Pm4Snapshot(d.regs), call, {}, {}};
  deferred.vs_physical = arena.size();
  arena.resize(arena.size() + microcode_offset, 0);
  arena.insert(arena.end(), d.vs_ucode, d.vs_ucode + size_t(d.vs_dwords) * 4);
  deferred.draw.vs_physical_size = microcode_offset + d.vs_dwords * 4;
  deferred.exports_memory = d.exports_memory;
  // Le rendu lit des indices grand boutistes (8in16 ou 8in32 selon leur taille). Un autre echange, ou des indices pris dans le
  // paquet (source 1, dont la memoire est reprise avant le rejeu) : copie dans l'arene, remise dans cet ordre.
  const uint32_t natural = call.indices_32bit ? 2 : 1;
  if (d.dma && (d.index_endian != natural || ((d.initiator >> 6) & 3) == 1)) {
    const size_t at = arena.size();
    const uint8_t* source = g_memory->TranslatePhysical(call.indices_address);
    arena.insert(arena.end(), source, source + call.indices_size);
    if (d.index_endian != natural) {
      xenos::SwapEndian(arena.data() + at, call.indices_size, d.index_endian);
      xenos::SwapEndian(arena.data() + at, call.indices_size, natural);
    }
    deferred.inline_indices = at;
  }
  g_pm4_frame.calls.push_back(deferred);
  ++drawn;
  // Le rendu suit la lecture du flux : la barriere n'attend que la fin.
  if (Pm4HeldFences() && g_pm4_frame.calls.size() >= kPm4PartCalls) {
    std::unique_lock<std::mutex> lock(g_queue_mutex);
    const bool free = !g_queued.has_value() && g_pm4_read >= g_pm4_ticket;
    lock.unlock();
    if (free) Pm4HandOver(true);
  }
}

// Le flux va prevenir le jeu : il peut des lors reecrire la memoire des dessins qui precedent. La console ne le previent qu'une fois ces dessins
// executes ; ici, une fois leur memoire lue. Interruption, mot que le flux peut relire lui-meme : attente ici.
void XdFrontPm4Signal() {
  if (!g_renderer || !Pm4HeldFences()) return;
  if (!g_pm4_frame.calls.empty()) Pm4HandOver(true);
  Pm4WaitRead();
  g_pm4_frame.after_fence = true;
}

void XdFrontPm4Fence(uint32_t* target, uint32_t value) {
  if (!g_renderer || !Pm4HeldFences()) {
    StoreFence(target, value);
    return;
  }
  ++g_diag_fences;
  if (!g_pm4_frame.calls.empty()) Pm4HandOver(true);
  {
    std::lock_guard<std::mutex> lock(g_queue_mutex);
    if (g_pm4_read >= g_pm4_ticket) StoreFence(target, value);
    else g_pm4_fences.push_back({g_pm4_ticket, target, value});
  }
  g_pm4_frame.after_fence = true;
}

void XdFrontPm4Copy(const uint32_t* regs) {
  if (!g_renderer) return;
  const uint32_t control = regs[0x2318];   // RB_COPY_CONTROL
  if (Pm4LogThisSwap())
    RTLOG_INFO("pm4copy ctl {:08X} base {:08X} pitch {:08X} info {:08X} 231C {:08X} 231D {:08X} woff {:08X} wscTL {:08X} BR {:08X} sscTL {:08X} BR {:08X} surf {:08X} col {:08X} depth {:08X} vp {:08X} {:08X} {:08X} {:08X}",
                control, regs[0x2319], regs[0x231A], regs[0x231B], regs[0x231C], regs[0x231D], regs[0x2080], regs[0x2081], regs[0x2082], regs[0x200E], regs[0x200F], regs[0x2000], regs[0x2001], regs[0x2002],
                regs[0x210F], regs[0x2110], regs[0x2111], regs[0x2112]);
  const uint32_t source = control & 7;     // 0..3 cible couleur, 4 profondeur
  ng::ResolveCall call;
  call.flags = (source == 4 ? 4u : 0u) | (control & 0x300);   // 0x100 / 0x200 : effacement couleur / profondeur apres la copie
  call.color_target = source < 4 ? source : 0;
  call.unscaled = true;
  // Region de la copie = fenetre de scissor (PA_SC_WINDOW_SCISSOR_TL/BR, origine 0) quand elle est plus petite que la destination d'au moins une
  // tuile 32x32 : mises a jour partielles (table de pages de la memoire virtuelle de Trials Fusion, 8x8 a 256x256 texels dans une destination
  // 2048x2048). Sinon (plein ecran, scissor par defaut 0x2000) : toute la destination, comme avant. XD_PM4_NOREGION=1 : ancien comportement.
  if (source < 4 && !std::getenv("XD_PM4_NOREGION")) {
    const uint32_t tl = regs[0x2081], br = regs[0x2082], dest_pitch = regs[0x231A] & 0x3FFF, dest_height = (regs[0x231A] >> 16) & 0x3FFF;
    const uint32_t dest_format = (regs[0x231B] >> 7) & 0x3F;
    const int32_t x1 = int32_t(br & 0x3FFF), y1 = int32_t((br >> 16) & 0x3FFF);
    if (dest_format != 61 && dest_pitch && dest_height && (tl & 0x3FFF) == 0 && ((tl >> 16) & 0x3FFF) == 0 && x1 > 0 && y1 > 0 &&
        uint32_t(x1) <= dest_pitch && uint32_t(y1) <= dest_height &&
        (((uint32_t(x1) + 31) & ~31u) < dest_pitch || ((uint32_t(y1) + 31) & ~31u) < dest_height)) {
      call.has_rect = true;
      call.rect[0] = call.rect[1] = 0;
      call.rect[2] = x1;
      call.rect[3] = y1;
    }
  }
  g_pm4_frame.calls.push_back({DeferredCall::Kind::kResolve, Pm4Snapshot(regs), {}, {}, call});
}

void XdFrontPm4Swap(const uint32_t* regs, uint32_t front_buffer, uint32_t width, uint32_t height) {
  (void)regs;
  if (!g_renderer) return;
  // cadence console connue (recipe.toml) : sans crochet Swap, XdFrontOnSwap ne la pose pas
  if (xd_profile::kConsoleFps > 0) ngpu::g_title_fps.store(xd_profile::kConsoleFps, std::memory_order_relaxed);
  ngpu::PaceSwap();   // ici c'est le processeur de commandes qui attend : le jeu suit par ses fences
  uint64_t& swaps = g_pm4_swaps;
  if (const char* trigger = std::getenv("XD_PM4_LOGSWAP_FILE"); trigger && ::unlink(trigger) == 0) g_pm4_log_next = swaps + 1;
  if (++swaps <= 3 || swaps % 600 == 0)
    RTLOG_INFO("native_gpu pm4: swap #{} front {:08X} {}x{} : {} calls, {} KB", swaps, front_buffer, width, height, g_pm4_calls + g_pm4_frame.calls.size(),
                g_pm4_frame.arena.size() >> 10);
  g_pm4_frame.front_buffer = front_buffer & 0x1FFFFFFF;
  Pm4HandOver(false);
  if (g_diag_on && swaps % 300 == 0) {
    RTLOG_INFO("native_gpu diag : {:.1f} barrieres, {:.1f} morceaux par image", g_diag_fences / 300.0, g_diag_parts / 300.0);
    g_diag_fences = g_diag_parts = 0;
  }
}

void XdFrontStart(runtime::Runtime* runtime) {
  runtime::kernel::xboxkrnl::EnableHostFiberSwitch(true);   // fibres du SDK du jeu (Trials Fusion : systeme de taches) sur piles hotes
  g_memory = runtime->memory();
  // Les liens « game: » / « d: » de l'hote sont en minuscules ; selon la version du runtime la correspondance est sensible a la casse et
  // les jeux ouvrent « D:\... » : memes liens en majuscules, vers le meme volume.
  if (auto* file_system = runtime->file_system()) {
    file_system->RegisterSymbolicLink("D:", "\\Device\\Harddisk0\\Partition1");
    file_system->RegisterSymbolicLink("GAME:", "\\Device\\Harddisk0\\Partition1");
  }
  // Cache de shaders compile avec le jeu : SPIR-V par cle de microcode
  native_gpu::StaticShaderProvider provider;
  if (!provider.Initialize()) {
    RTLOG_ERROR("native_gpu: shader cache unreadable");
    return;
  }
  g_watcher = std::make_unique<PhysicalWriteWatcher>(g_memory);
  g_core = std::make_unique<ng::Core>();
  ng::Profile profile;
  for (const uint64_t* k = xd_profile::kInterfaceVertexShaders; *k; ++k) profile.interface_vertex_shaders.push_back(*k);
  for (const uint64_t* k = xd_profile::kCornerVertexShaders; *k; ++k) profile.corner_vertex_shaders.push_back(*k);
  profile.scene_pitch_min = xd_profile::kScenePitchMin;
  profile.scene_pitch_max = xd_profile::kScenePitchMax;
  profile.msaa_grid = true;
  profile.edram_color_bits = true;
  const char* split = std::getenv("DASH_NGPU_SPLIT");   // mesure : dessins par soumission, 0 = une seule par image
  // Flux PM4 : une soumission tous les 300 dessins fait travailler le GPU pendant l'enregistrement, et l'attente des exports memoire
  // (FinishExports, au milieu de l'image) ne porte plus que sur la fin (Trials Evolution : 10,8 -> 7,1 ms par image). 100 gagnait
  // 1,5 ms de plus pour 260 Mio de memoire GPU en plus.
  profile.split_draws = split ? uint32_t(std::atoi(split)) : XdNuiPresent() ? 100 : XdFrontPm4Mode() ? 300 : 0;
  std::string error;
  if (!g_core->Initialize(g_memory->TranslatePhysical(0), FindShaderContainer, g_watcher.get(), profile, &error)) {
    RTLOG_ERROR("native_gpu: core initialization failed: {}", error);
    g_core.reset();
    return;
  }
  for (size_t i = 0; i < g_shaderCacheEntryCount; ++i) {
    std::vector<uint8_t> spirv;
    const uint64_t key = g_shaderCacheEntries[i].hash;
    if (provider.Find(key, spirv)) {
      g_core->shaders().AddBlob(key, std::move(spirv));
      g_known.insert(key);
    }
  }
  g_renderer = &g_core->renderer();
  {
    std::error_code ec;
    std::filesystem::create_directories(runtime->cache_root(), ec);
    g_renderer->LoadPipelineCache((runtime->cache_root() / "native_pipelines.bin").string());
  xd_translate::CacheRoot() = runtime->cache_root();
  g_renderer->pace_log_ = [](const char* line) { RTLOG_INFO("{}", line); };
  }
  // Rampe d'affichage : le D3D regle l'ecran par une rampe ecrite dans le tampon de commandes (non lu ici) ; approximation par une
  // puissance (docs/ngpu_core.md, « 6770 facade », rampe d'affichage).
  const double power = RTCVAR_GET(native_gpu_gamma) / 100.0;
  if (power > 0.0 && power != 1.0) {
    uint32_t ramp[256];
    for (int i = 0; i < 256; ++i) {
      const uint32_t v = uint32_t(std::lround(1023.0 * std::pow(i / 255.0, power)));
      ramp[i] = v << 20 | v << 10 | v;
    }
    g_renderer->SetGammaRamp(ramp);
  }
  std::thread(RendererThread).detach();
  // Diagnostic XD_MEMDUMP=<fichier declencheur> : a chaque apparition du fichier (un "adresse_physique_hex longueur_hex" par ligne), la plage de memoire
  // invitee physique est ecrite dans /tmp/xd_memdump_<adresse>.bin (lecture hors ptrace : le noyau interdit /proc/pid/mem entre processus freres).
  if (const char* trigger = std::getenv("XD_MEMDUMP"); trigger && *trigger) {
    std::thread([path = std::string(trigger)] {
      for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        FILE* f = std::fopen(path.c_str(), "r");
        if (!f) continue;
        unsigned long address = 0, length = 0;
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        char line[256];
        while (std::fgets(line, sizeof line, f)) {
          char pattern[64] = {};
          const int n = std::sscanf(line, "%lx %lx %63s", &address, &length, pattern);
          if (n == 3 && std::strlen(pattern) == 32) {   // "<adresse> <longueur> <16 octets hex>" : remplit la plage de ce motif (essai : quelle texture lit ce cache ?)
            uint8_t block[16];
            for (int i = 0; i < 16; ++i) { unsigned v = 0; std::sscanf(pattern + 2 * i, "%2x", &v); block[i] = uint8_t(v); }
            uint8_t* dst = g_memory->TranslatePhysical(uint32_t(address));
            for (unsigned long o = 0; o + 16 <= length; o += 16) std::memcpy(dst + o, block, 16);
            if (g_watcher) g_watcher->Written(uint32_t(address), uint32_t(length));
            RTLOG_INFO("[memdump] {:08X} + {:X} rempli", uint32_t(address), uint32_t(length));
          } else if (n >= 2) ranges.emplace_back(uint32_t(address), uint32_t(length));
        }
        std::fclose(f);
        ::unlink(path.c_str());
        for (auto [a, n] : ranges) {
          char name[96];
          std::snprintf(name, sizeof name, "/tmp/xd_memdump_%08X.bin", a);
          if (FILE* out = std::fopen(name, "wb")) {
            std::fwrite(g_memory->TranslatePhysical(a), 1, n, out);
            std::fclose(out);
            RTLOG_INFO("[memdump] {:08X} + {:X} -> {}", a, n, name);
          }
        }
      }
    }).detach();
  }
  if (XdFrontWantsCommandSink()) InstallCommandSink();
  RTLOG_INFO("native_gpu: ngpu_core on '{}', {} shaders, no GPU plugin", g_core->device_name(), g_known.size());
}
