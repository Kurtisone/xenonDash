// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - suivi du squelette d'un jeu Kinect : execution native des tampons de commandes de sa bibliotheque NUI.
//
// La NUI liee dans le jeu enregistre a l'init sa classification GPU (profondeur -> parties du corps) dans des tampons de commandes D3D et
// les rejoue a chaque image du capteur par RunCommandBufferAsync (role RunCommandBuffer de tools/d3d_match.py ; Kinect Adventures! :
// 82C27890, 5 appels par image depuis sub_82D1F720). La facade ne voit que l'enregistrement : sans cette execution la NUI relit des
// resultats nuls, aucun joueur n'est suivi et le menu attend pour toujours. Meme executeur que dashnui (ngpu_core/src/nui_commands.h).
//
// Le travail a son propre noyau de rendu (peripherique Vulkan, EDRAM, textures), cree au premier appel : il ne se mele pas a l'image
// du jeu, qu'un autre fil rend au meme moment ; les deux ne communiquent que par la memoire invitee. Pas de grille MSAA
// (Profile::msaa_grid) : ces passes lisent la position du pixel (docs/kinect_skeleton.md, CAUSE 12).
// Shaders : seconde traduction, avec l'extension XENOS_RECOMP_NGPU (lecture brute des sommets, export memoire), des shaders de l'image du
// jeu (tools/recipe_build.py, shaders/nui/nui_shader_cache.cpp).
// DASH_NGPU_NUICMD=0 : desactive ; DASH_NGPU_NUICMDLOG=1 : bilan toutes les 300 executions ; DASH_NGPU_NUICMDAT=n : trace de l'execution n ;
// DASH_NGPU_DIAG=1 : cadence ; DASH_NUI_POSE=<fichier> : gestes du banc (ApplyTestPose).

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/system/kernel_state.h>

#include "device.h"
#include "device_layout.h"
#include "ngpu.h"
#include "nui_commands.h"
#include "pm4_reader.h"
#include "write_watcher.h"
#include "xd_front.h"
#include "xd_project.h"

// Tables du cache de shaders NUI : memes noms que le cache du jeu (sortie de XenosRecomp), renommes ici.
#ifdef XD_NUI_SHADERS
#define g_shaderCacheEntries g_nuiShaderCacheEntries
#define g_shaderCacheEntryCount g_nuiShaderCacheEntryCount
#define g_compressedDxilCache g_nuiCompressedDxilCache
#define g_dxilCacheCompressedSize g_nuiDxilCacheCompressedSize
#define g_dxilCacheDecompressedSize g_nuiDxilCacheDecompressedSize
#define g_compressedSpirvCache g_nuiCompressedSpirvCache
#define g_spirvCacheCompressedSize g_nuiSpirvCacheCompressedSize
#define g_spirvCacheDecompressedSize g_nuiSpirvCacheDecompressedSize
#define StaticShaderProvider NuiStaticShaderProvider
#include "static_shader_provider.h"
#include "nui_shader_cache.cpp"
#endif

namespace ng = native_gpu;
namespace nui = native_gpu::nui;

bool XdNuiShaderKnown(uint64_t key) {
#ifdef XD_NUI_SHADERS
  static const std::unordered_set<uint64_t> keys = [] {
    std::unordered_set<uint64_t> k;
    for (size_t i = 0; i < g_shaderCacheEntryCount; ++i) k.insert(g_shaderCacheEntries[i].hash);
    return k;
  }();
  return keys.count(key) != 0;
#else
  (void)key;
  return false;
#endif
}

namespace {

std::mutex g_mutex;   // un tampon a la fois : le moteur n'a qu'un fil
std::unique_ptr<ngpu::PhysicalWriteWatcher> g_watcher;
std::unique_ptr<ng::Core> g_core;
bool g_failed = false;

bool EnsureCore() {
  if (g_core || g_failed) return g_core != nullptr;
  g_failed = true;
#ifdef XD_NUI_SHADERS
  auto* memory = runtime::system::kernel_memory();
  ng::NuiStaticShaderProvider provider;
  if (!provider.Initialize()) {
    RTLOG_ERROR("native_gpu nui: cache de shaders illisible");
    return false;
  }
  g_watcher = std::make_unique<ngpu::PhysicalWriteWatcher>(memory);
  auto core = std::make_unique<ng::Core>();
  std::string error;
  ng::Profile profile;   // aucune echelle de scene : chaque passe a la taille de la surface invitee
  profile.scene_pitch_min = 1u << 30;
  profile.scene_pitch_max = 0;
  if (!core->Initialize(memory->TranslatePhysical(0), XdFrontShaderContainer, g_watcher.get(), profile, &error)) {
    RTLOG_ERROR("native_gpu nui: noyau de rendu non cree : {}", error);
    return false;
  }
  size_t loaded = 0;
  for (size_t i = 0; i < g_shaderCacheEntryCount; ++i) {
    std::vector<uint8_t> spirv;
    const uint64_t key = g_shaderCacheEntries[i].hash;
    if (!provider.Find(key, spirv)) continue;
    core->shaders().AddBlob(key, std::move(spirv));
    ++loaded;
  }
  g_core = std::move(core);
  g_failed = false;
  RTLOG_INFO("native_gpu nui: noyau de rendu du suivi Kinect sur '{}', {} shaders", g_core->device_name(), loaded);
  return true;
#else
  RTLOG_ERROR("native_gpu nui: le jeu rejoue des tampons de commandes NUI mais a ete construit sans leurs shaders : aucun suivi du joueur");
  return false;
#endif
}

class GameNuiHost final : public nui::Host {
 public:
  ng::Renderer& renderer() override { return g_core->renderer(); }
  uint8_t* Translate(uint32_t physical) override { return runtime::system::kernel_memory()->TranslatePhysical(physical); }
  void Written(uint32_t address, uint32_t size) override {
    g_watcher->Written(address, size);
    XdFrontGuestWritten(address, size);   // textures de l'image du jeu (silhouette, vignette du joueur)
  }
  bool FindShader(bool vertex, uint32_t address, uint32_t dwords, nui::ShaderRef& out) override {
    if (!dwords || dwords > 8192) return false;
    const uint8_t* ucode = Translate(address & 0x1FFFFFFF);
    const uint64_t direct = XXH3_64bits(ucode, size_t(dwords) * 4);
    auto [it, fresh] = keys_.try_emplace(direct, direct);
    if (fresh && !XdNuiShaderKnown(direct)) {   // vertex shader dont D3D a reecrit les vfetch : cle du conteneur d'origine
      const uint64_t original = vertex ? XdFrontMaskedShaderKey(ucode, dwords) : 0;
      it->second = original && XdNuiShaderKnown(original) ? original : 0;
      if (!it->second) {
        RTLOG_WARN("native_gpu nui: {} shader {:016X} ({} mots, adresse {:08X}) absent du cache NUI : passe ignoree", vertex ? "vertex" : "pixel", direct, dwords,
                   address);
        XdFrontDumpNuiShader(direct, vertex, ngpu::BuildContainer(vertex, ucode, dwords));
      }
    }
    if (!it->second) return false;
    out.key = it->second;
    if (vertex) {   // partie physique telle que le moteur la lit : constantes litterales (posees par le tampon), puis le microcode charge
      uint32_t offset = 0;
      if (const uint8_t* container = XdFrontShaderContainer(out.key)) offset = ngpu::Be32(container + ngpu::Be32(container + 0x18));
      physical_.assign(offset, 0);
      physical_.insert(physical_.end(), ucode, ucode + size_t(dwords) * 4);
      out.physical = physical_.data();
      out.physical_size = uint32_t(physical_.size());
    }
    return true;
  }
  void Draw(const nui::ShaderRef& vs, const nui::ShaderRef* ps, const uint8_t* state, const nui::DrawParams& p) override {
    ng::DrawCall call;
    call.state.data = state;
    call.vs_key = vs.key;
    call.ps_key = ps ? ps->key : 0;
    call.vs_physical = vs.physical;
    call.vs_physical_size = vs.physical_size;
    call.primitive = p.primitive;
    call.count = p.count;
    call.start = p.start;
    call.base_vertex = p.base_vertex;
    call.indices_address = p.indices_address;
    call.indices_size = p.indices_size;
    call.indices_32bit = p.indices32;
    call.color_targets = p.color_targets;
    call.honor_vte = true;
    if (!ps && (call.state.Reg(xenos::reg::RB_COLOR_MASK) & 0xF)) {   // sans pixel shader le Xenos n'ecrit aucune couleur
      masked_.assign(state, state + xenos::kCanonicalStateSize);
      uint8_t* mask = masked_.data() + xenos::RegisterOffset(xenos::reg::RB_COLOR_MASK);
      ngpu::PutBe32(mask, ngpu::Be32(mask) & ~0xFu);
      call.state.data = masked_.data();
    }
    g_core->renderer().Draw(call);
  }

 private:
  std::unordered_map<uint64_t, uint64_t> keys_;   // empreinte du microcode charge -> cle du cache (0 : absent)
  std::vector<uint8_t> physical_, masked_;
};

void LogRun(uint32_t cmdbuf, uint32_t select_hi, const nui::RunStats& s, double ms) {
  static const bool verbose = [] { const char* e = std::getenv("DASH_NGPU_NUICMDLOG"); return e && e[0] != '0'; }();
  static std::map<uint32_t, uint64_t> runs;
  const uint64_t r = ++runs[cmdbuf];
  if (r <= 2 || (verbose && r % 300 == 0)) {
    std::string unknown;
    for (const auto& [op, n] : s.unknown_ops) unknown += fmt::format(" op{:02X}x{}", op, n);
    for (const auto& [address, n] : s.unknown_microcode) unknown += fmt::format(" shader{:08X}x{}", address, n);
    RTLOG_INFO("native_gpu nui: tampon {:08X} (selecteur {:08X}, execution {}) : {:.1f} ms, {} segments, {} dessins, {} copies ({} relues), {} predication, {} shader "
               "inconnu, {} shader interne, {} autre, {} exports ({} octets){}{}", cmdbuf, select_hi, r, ms, s.segments, s.draws, s.copies, s.readback, s.predicated,
               s.unknown_shader, s.immediate, s.other_mode, s.exports, s.export_bytes, unknown.empty() ? "" : " ; inconnus", unknown);
  }
  static const bool diag = std::getenv("DASH_NGPU_DIAG") != nullptr;
  if (!diag) return;
  static auto since = std::chrono::steady_clock::now();
  static double sum = 0;
  static uint32_t n = 0;
  sum += ms;
  ++n;
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
  if (secs < 10) return;
  nui::Costs& c = nui::costs();
  RTLOG_INFO("native_gpu nui diag : {:.1f} tampons/s, {:.2f} ms moyen, occupation {:.0f} % ; par tampon : dessins {:.2f} ms, exports {:.2f} ms, copies {:.1f} "
             "(attente et ecriture {:.2f} ms)", n / secs, sum / n, sum / (secs * 10), c.draw_ms / n, (c.finish_ms + c.copy_ms) / n, double(c.copies) / n,
             c.flush_total_ms / n);
  c = nui::Costs{};
  sum = 0;
  n = 0;
  since = std::chrono::steady_clock::now();
}
}  // namespace

// RunCommandBufferAsync(device, jeton, tampon, selecteur), apres la fonction d'origine : le resultat est en memoire invitee au retour,
// donc avant le rappel InsertCallback que la NUI insere ensuite pour le lire.
void XdFrontRunCommandBuffer(uint8_t* base, uint32_t device, uint32_t cmdbuf, uint32_t select_hi) {
  static const bool on = [] { const char* e = std::getenv("DASH_NGPU_NUICMD"); return !(e && e[0] == '0'); }();
  if (!on || !cmdbuf || XdFrontPm4Mode()) return;   // le lecteur PM4 execute deja les INDIRECT_BUFFER de l'anneau
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!EnsureCore()) return;
  const auto start = std::chrono::steady_clock::now();
  alignas(16) static uint8_t state[xenos::kCanonicalStateSize];
  XdFrontCanonicalState(base, device, state);   // etat de depart : le peripherique d'enregistrement ; le tampon ecrit ensuite ce qu'il utilise
  static GameNuiHost host;
  g_core->renderer().BeginFrame();
  // Diagnostic : trace complete (dessins, copies, stderr) de l'execution numero DASH_NGPU_NUICMDAT de chaque tampon (NUICMDLOG=2 : contenu).
  static const long trace_at = [] { const char* e = std::getenv("DASH_NGPU_NUICMDAT"); return e ? std::atol(e) : -1; }();
  static std::map<uint32_t, long> executions;
  const bool trace = trace_at >= 0 && ++executions[cmdbuf] == trace_at;
  if (trace) std::fprintf(stderr, "[nui-tampon] %08X selecteur %08X execution %ld\n", cmdbuf, select_hi, trace_at);
  const nui::RunStats stats = nui::ExecuteCommandBuffer(host, base, cmdbuf, select_hi, state, trace);
  g_core->renderer().EndFrame(0);   // une image par tampon : rend les tampons d'envoi et les textures retirees
  LogRun(cmdbuf, select_hi, stats, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

namespace {
// Banc seulement (DASH_NUI_POSE=<fichier>, absent par defaut) : aucun enregistrement du capteur ne contient les gestes des menus et des jeux.
// Le dernier joueur reellement suivi est conserve, et le fichier, relu quand il change, deplace sa main droite et son corps :
// « hx hy hz [bx by bz] » en metres ; h = main droite par rapport a l'epaule droite, b = decalage du corps entier. Mouvement borne a 3 cm
// par trame. Verifie la suite du jeu (menus, epreuves, rendu), pas le suivi.
void ApplyTestPose(uint8_t* base, uint32_t frame) {
  static const char* path = std::getenv("DASH_NUI_POSE");
  if (!path) return;
  static uint8_t held[448];
  static bool have = false;
  static float target[6] = {}, current[6] = {};
  static std::filesystem::file_time_type stamp{};
  std::error_code ec;
  if (const auto t = std::filesystem::last_write_time(path, ec); !ec && t != stamp) {
    if (FILE* f = std::fopen(path, "r")) {
      float v[6] = {};
      if (std::fscanf(f, "%f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4, v + 5) >= 3) std::memcpy(target, v, sizeof v), stamp = t;
      std::fclose(f);
    }
  }
  uint32_t skeleton = 0;
  for (uint32_t i = 0; i < 6 && !skeleton; ++i)
    if (RT_LOAD_U32(frame + 0x30 + 448 * i) == 2) skeleton = frame + 0x30 + 448 * i;
  const bool posed = stamp != std::filesystem::file_time_type{};
  if (skeleton && (!have || !posed)) std::memcpy(held, base + skeleton, sizeof held), have = true;   // corps fige des la premiere pose
  if (!have || !posed) return;
  if (!skeleton) skeleton = frame + 0x30;
  std::memcpy(base + skeleton, held, sizeof held);
  for (int k = 0; k < 6; ++k) current[k] += std::clamp(target[k] - current[k], -0.03f, 0.03f);
  auto at = [&](uint32_t offset) {
    float v;
    const uint32_t bits = ngpu::Be32(base + skeleton + offset);
    std::memcpy(&v, &bits, 4);
    return v;
  };
  auto put = [&](uint32_t offset, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    ngpu::PutBe32(base + skeleton + offset, bits);
  };
  constexpr uint32_t kJoints = 0x20, kStates = 0x160, kShoulder = 8, kElbow = 9, kWrist = 10, kHand = 11;
  for (uint32_t k = 0; k < 3; ++k) {
    const float shoulder = at(kJoints + 16 * kShoulder + 4 * k);
    put(kJoints + 16 * kElbow + 4 * k, shoulder + current[k] * 0.5f);
    put(kJoints + 16 * kWrist + 4 * k, shoulder + current[k] * 0.85f);
    put(kJoints + 16 * kHand + 4 * k, shoulder + current[k]);
    put(0x10 + 4 * k, at(0x10 + 4 * k) + current[3 + k]);
    for (uint32_t j = 0; j < 20; ++j) put(kJoints + 16 * j + 4 * k, at(kJoints + 16 * j + 4 * k) + current[3 + k]);
  }
  for (uint32_t j : {kElbow, kWrist, kHand}) ngpu::PutBe32(base + skeleton + kStates + 4 * j, 2);
}

// Plan du sol de la trame (+0x10 : normale, hauteur). La bibliothèque du jeu l'oriente avec acos(a.b) de deux verticales mesurées : un produit
// arrondi au-dessus de 1 donne une normale NaN, que le lissage des jeux garde ensuite pour toujours (Kinect Adventures! : « JOIN IN » sans fin).
// Remplacée par la verticale mesurée (+0x20), la hauteur restant bonne ; sans verticale, plan nul = sol inconnu.
void RepairFloorPlane(uint8_t* base, uint32_t frame) {
  auto at = [&](uint32_t offset) { return std::bit_cast<float>(RT_LOAD_U32(frame + offset)); };
  auto finite = [&](uint32_t offset, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k)
      if (!std::isfinite(at(offset + 4 * k))) return false;
    return true;
  };
  if (finite(0x10, 4)) return;
  const bool usable = finite(0x20, 3) && std::isfinite(at(0x1C));
  for (uint32_t k = 0; k < 3; ++k) RT_STORE_U32(frame + 0x10 + 4 * k, usable ? RT_LOAD_U32(frame + 0x20 + 4 * k) : 0);
  if (!usable) RT_STORE_U32(frame + 0x1C, 0);
  static uint32_t lines = 0;
  if (lines++ < 8) RTLOG_WARN("[nui] plan du sol invalide (NaN) dans la trame {} : {}", RT_LOAD_U32(frame + 8), usable ? "verticale mesurée utilisée" : "sol déclaré inconnu");
}
}  // namespace

// NuiSkeletonGetNextFrame(delai, trame) du jeu, apres la fonction d'origine : trame = 6 squelettes de 448 octets a partir de +0x30, etat en +0
// (2 = suivi, 1 = position seule), identifiant en +4. Journal borne : chaque changement du nombre de joueurs suivis (64 lignes), cadence
// toutes les 10 s (memes mots que le Dashboard, dash_xam_redirect.cpp : `tools/xd log` lit les deux).
void XdFrontNuiSkeletonFrame(uint8_t* base, uint32_t frame, uint32_t result) {
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  static auto since = std::chrono::steady_clock::now();
  static uint32_t calls = 0, frames = 0, tracked_frames = 0, lines = 0;
  static int last = -1;
  ++calls;
  if (frame && int32_t(result) >= 0) {
    RepairFloorPlane(base, frame);
    ApplyTestPose(base, frame);
    int tracked = 0, positioned = 0;
    std::string states;
    for (int i = 0; i < 6; ++i) {
      const uint32_t skeleton = frame + 0x30 + 448 * i, state = RT_LOAD_U32(skeleton);
      tracked += state == 2;
      positioned += state == 1;
      states += fmt::format("{}{}/{:X}", i ? " " : "", state, RT_LOAD_U32(skeleton + 4));
    }
    ++frames;
    tracked_frames += tracked > 0;
    if (tracked != last && lines < 64) {
      ++lines;
      last = tracked;
      RTLOG_INFO("[nui] trame de squelettes du jeu : {} suivi(s), {} en position seule, état/identifiant [{}]", tracked, positioned, states);
      std::string head;
      for (uint32_t o = 0; o < 0x30; o += 4) head += fmt::format("{}{:08X}", o ? " " : "", RT_LOAD_U32(frame + o));
      RTLOG_INFO("[nui] en-tête +0..+2F (date, numéro, drapeaux, plan du sol, gravité) : {}", head);
      for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t skeleton = frame + 0x30 + 448 * i;
        if (RT_LOAD_U32(skeleton) != 2) continue;
        auto at = [&](uint32_t offset) {
          float v;
          const uint32_t bits = RT_LOAD_U32(skeleton + offset);
          std::memcpy(&v, &bits, 4);
          return v;
        };
        static constexpr std::pair<uint32_t, const char*> kShown[] = {{0, "hanches"}, {3, "tête"}, {4, "épaule G"}, {7, "main G"}, {8, "épaule D"}, {11, "main D"}};
        std::string joints;
        for (const auto& [j, name] : kShown)
          joints += fmt::format(" ; {} {:.2f},{:.2f},{:.2f},{:.2f}/{}", name, at(0x20 + 16 * j), at(0x24 + 16 * j), at(0x28 + 16 * j), at(0x2C + 16 * j),
                                RT_LOAD_U32(skeleton + 0x160 + 4 * j));
        RTLOG_INFO("[nui] articulations (x,y,z,w m/état) id {:X}{}", RT_LOAD_U32(skeleton + 4), joints);
        break;
      }
    }
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
  if (secs < 10) return;
  RTLOG_INFO("[nui] cadence des squelettes vus par le jeu : {:.1f} appels/s, {:.1f} trames nouvelles/s, joueur suivi {:.0f} %", calls / secs, frames / secs,
             frames ? 100.0 * tracked_frames / frames : 0.0);
  since = std::chrono::steady_clock::now();
  calls = frames = tracked_frames = 0;
}
