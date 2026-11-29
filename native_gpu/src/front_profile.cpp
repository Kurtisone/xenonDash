// SPDX-License-Identifier: GPL-3.0-or-later
// native_gpu : facade D3D du Dashboard 13604 (XDK 2.0.20158) sur le noyau de rendu commun ngpu_core. Aucun plugin GPU, aucune lecture
// de tampon de commandes : les fonctions D3D de la XDK liees dans dash.xex sont crochetees, le noyau rend l'etat Xenos que le D3D
// invite a deja ecrit dans son peripherique (docs/ngpu_core.md, « Dashboard Kinect 13604 »).
//
// Origine : meme principe que front6770.cpp (Dashboard 6770) et que la facade generique games/_generic/native/front.cpp (reprise de la
// couche D3D native de Skate1Native, Kurtisone/Skate1Recompiled, GPL-3.0, commit 81805f51), avec les differences de la XDK 20158 :
//   - le D3D invite ecrit ses constantes et ses fetch constants DANS le peripherique (disposition canonique, sauf les objets shader
//     et le tampon d'indices decales de 184 octets) : l'ombre est un instantane du peripherique (xenos::Canonicalize), sans crochet
//     Set*ShaderConstantF ni SetTexture ;
//   - le D3D patche lui-meme les vfetch du microcode du vertex shader selon la declaration : la facade lit la partie physique de
//     l'objet APRES l'appel d'origine (comme la facade generique), sans table de declarations ;
//   - les dessins UP passent par BeginVertices (DrawVerticesUP en est une enveloppe) : ouverts au crochet, clos au prochain appel D3D
//     suivi (DrawVerticesUP fond EndVertices dans son corps) ; DrawIndexedVerticesUP est crochete a part.
// Le rendu est synchrone (comme 6770) : chaque appel est execute par le noyau dans le fil appelant, sous un verrou.
//
// Crochets : NGPU_HOOK(<adresse>) de ngpu.h, adresses de profiles/dash13604.h ; l'enveloppeur de d3d_trace.cpp les appelle.

#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <rex/system/kernel_state.h>

#include "device.h"
#include "device_layout.h"
#include "ngpu.h"
#include "vk_backend.h"
#include "write_watcher.h"
#include NGPU_PROFILE_HEADER

// DASH_NGPU_TRACE_SEQ=1 : trace la sequence de rendu du Dashboard, dans l'ordre. C'est la mesure
// qui manquait : le Dashboard n'atteint jamais son Swap, donc aucune image n'est presentee. Il faut
// savoir jusqu'ou sa boucle d'image va (BeginTiling, Resolve, Draw...).
namespace {
void TraceSeq(const char* what) {
  static const bool on = std::getenv("DASH_NGPU_TRACE_SEQ") != nullptr;
  if (!on) return;
  static std::atomic<long> n{0};
  if (++n <= 40) std::fprintf(stderr, "[seq] %s\n", what);
}
}  // namespace

namespace ngpu {
// Superposition de l'overlay du HUD de XAM (hud_front.cpp, palier N2) : symbole faible, absent des builds sans HUD recompile.
bool HudComposite(uint32_t* pixels, uint32_t w, uint32_t h) __attribute__((weak));

// Lame Guide (bouton Xbox) : composee APRES le HUD, dans le meme tampon R10G10B10A2. Fournie par
// dash_guide_front.cpp quand la lame est active. Renvoie true si l'image a ete modifiee.
bool GuideComposite(uint32_t* pixels, uint32_t w, uint32_t h) __attribute__((weak));
void NullGpuAttach(uint32_t dev);
void NullGpuInsertCallback(uint32_t type, uint32_t fn, uint32_t context);
void NullGpuCompleteNow(uint8_t* base, uint32_t dev);
void NextFrame();
}  // namespace ngpu

namespace {

using namespace ngpu;
namespace ng = native_gpu;

// ---- une instance, un verrou ----
struct ShaderObject {
  bool pixel = false;
  uint64_t key = 0;
  uint32_t virtual_size = 0, physical_size = 0, microcode_offset = 0;
  std::vector<std::pair<uint32_t, uint32_t>> vfetch;  // vertex shader : (adresse d'instruction, usage) des elements d'entree
};

struct InlineDraw {
  bool open = false;
  uint32_t vertices = 0, primitive = 0, count = 0, stride = 0, vs = 0, ps = 0;
  std::vector<uint8_t> state;      // ombre au moment de BeginVertices
  std::vector<uint8_t> vs_physical;  // microcode patche pour ce dessin
  float planes[24] = {};
};

struct Front {
  std::mutex mutex;
  bool init_tried = false;
  std::unique_ptr<PhysicalWriteWatcher> watcher;
  std::unique_ptr<ng::Core> core;
  bool in_frame = false;
  uint64_t frames = 0;
  uint32_t device = 0, candidate = 0;
  uint32_t front_buffer = 0;
  std::unordered_map<uint32_t, ShaderObject> objects;               // objet D3D -> infos (cache)
  std::unordered_map<uint64_t, std::vector<uint8_t>> containers;    // cle -> conteneur (virtuel + physique), copie
  std::map<std::string, int> missing;
  InlineDraw inl;
  alignas(16) uint8_t shadow[xenos::kCanonicalStateSize] = {};
  std::vector<uint8_t> scratch, scratch_idx, vs_copy;
  uint64_t draws = 0, clipped = 0, skipped = 0, clears = 0, resolves = 0, tiling = 0;
  struct Pending {   // Resolve de dashnui dont le contenu doit etre ecrit dans la memoire invitee
    uint32_t dest = 0, width = 0, height = 0, pitch = 0, bytes = 0, endian = 0, format = 0;
  };
  std::vector<Pending> pending;
};
// Le Dashboard et dashnui.xex (qui cree son propre peripherique D3D sur la meme bibliotheque) ont chacun leur noyau de rendu, leur
// EDRAM et leurs textures : g_fronts[0] et g_fronts[1] = les deux peripheriques, dans l'ordre de reconnaissance (dashnui s'initialise avant le premier
// dessin du Dashboard : l'ordre ne dit pas lequel est lequel ; une relecture est demandee par l'appelant : lr dans dashnui). `g` est le front du
// peripherique de l'appel en cours (SelectFront, en tete de chaque crochet).
Front g_fronts[3];  // [2] : front neutre (device 0, jamais attribue) pour les appels d'un peripherique pas encore reconnu
constexpr int kFronts = 2;
thread_local Front* t_front = &g_fronts[2];
#define g (*t_front)

const xenos::DeviceLayout& Layout() {
  static const xenos::DeviceLayout layout = [] {
    xenos::DeviceLayout l;
    l.index_buffer = ngpu_profile::kIndexBuffer;
    l.pixel_shader = ngpu_profile::kPixelShader;
    l.vertex_shader = ngpu_profile::kVertexShader;
    return l;
  }();
  return layout;
}

bool Evlog() {
  static const bool on = std::getenv("DASH_NGPU_EVLOG") != nullptr;
  return on;
}

// Dossier des <cle>.spv : DASH_NGPU_SHADERS, sinon <game_data_root>/shaders/dash (fixé par dash_app_base.cpp ; relatif
// au dossier courant en repli, qui est le dossier de données sous l'AppImage).
std::string ShaderDir() {
  const char* e = std::getenv("DASH_NGPU_SHADERS");
  return e && *e ? e : "shaders/dash";
}
// Shader absent : un dossier absent donne un seul message (lancer la régénération) ; un dossier présent mais incomplet donne
// une ligne par shader.
void ReportMissingShader(uint64_t key, bool pixel, uint32_t object) {
  static bool dir_reported = false;
  const std::string dir = ShaderDir();
  struct stat st;
  if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
    if (!dir_reported) {
      dir_reported = true;
      NGPU_ERR("shaders natifs du Dashboard introuvables dans %s : lancer la régénération (XenonDash --regen-shaders)", dir.c_str());
    }
    return;
  }
  NGPU_ERR("SPIR-V introuvable pour le shader %s %016llX (objet %08X) dans %s", pixel ? "PS" : "VS", (unsigned long long)key, object, dir.c_str());
}

std::string MissingDir() {
  const char* e = std::getenv("DASH_NGPU_MISSING");
  return e && *e ? e : "";
}

bool FileExists(const std::string& p) {
  struct stat st;
  return ::stat(p.c_str(), &st) == 0;
}

// Appelee avec g.mutex tenu.
bool EnsureCore() {
  if (g.core) return true;
  if (g.init_tried) return false;
  g.init_tried = true;
  auto* memory = rex::system::kernel_memory();
  g.watcher = std::make_unique<PhysicalWriteWatcher>(memory);
  auto core = std::make_unique<ng::Core>();
  Front* self = &g;
  ng::Profile profile;  // Dashboard : aucune echelle de scene ni liste d'interface (pas d'image elargie)
  profile.scene_pitch_min = 1u << 30;
  profile.scene_pitch_max = 0;
  std::string error;
  if (!core->Initialize(
          memory->TranslatePhysical(0),
          [self](uint64_t key) -> const uint8_t* {
            auto it = self->containers.find(key);
            return it == self->containers.end() ? nullptr : it->second.data();
          },
          g.watcher.get(), profile, &error)) {
    NGPU_ERR("noyau de rendu : %s", error.c_str());
    return false;
  }
  std::fprintf(stderr, "[ngpu] noyau ngpu_core sur '%s' (profil 13604)\n", core->device_name().c_str());
  // Rampe d'affichage : meme approximation que le Dashboard 6770 (puissance 1,16 ; DASH_NGPU_GAMMA=<p>, 1 = aucune), le D3D regle l'ecran
  // par une rampe PWL ecrite dans le tampon de commandes, non lu ici.
  {
    double power = 1.16;
    if (const char* e = std::getenv("DASH_NGPU_GAMMA")) power = std::atof(e);
    if (power > 0.0 && power != 1.0) {
      uint32_t ramp[256];
      for (int i = 0; i < 256; ++i) {
        const uint32_t v = uint32_t(std::lround(1023.0 * std::pow(i / 255.0, power)));
        ramp[i] = v << 20 | v << 10 | v;
      }
      core->renderer().SetGammaRamp(ramp);
    }
  }
  g.core = std::move(core);
  return true;
}

void BeginFrameIfNeeded() {
  if (!g.in_frame) {
    g.core->renderer().BeginFrame();
    g.in_frame = true;
  }
}

// ---- peripherique : capture a l'execution (r3 d'une methode du peripherique, confirmee par deux appels de suite) ----
bool PlausibleDevice(const uint8_t* base, uint32_t device) {
  if (device < 0x10000 || device >= 0xF0000000u || (device & 3)) return false;
  const uint32_t fence = Be32(base + device + ngpu_profile::kFencePtr);
  return fence == 0 || (fence >= 0x10000 && !(fence & 3));
}
// Choisit le front du peripherique `device` (en tete de chaque crochet, avant de prendre le verrou). Un peripherique inconnu est
// reconnu apres deux sightings de suite (comme avant) et prend le premier front libre : le Dashboard d'abord, dashnui ensuite.
void SelectFront(const uint8_t* base, uint32_t device) {
  static const bool trace_cand = std::getenv("DASH_NGPU_DEVCAND") != nullptr;
  t_front = &g_fronts[2];
  for (Front& f : g_fronts) {
    if (f.device == device && device) {
      t_front = &f;
      return;
    }
  }
  static std::mutex m;
  static uint32_t cands[4] = {};
  static int next = 0;
  std::lock_guard<std::mutex> lock(m);
  if (trace_cand) std::fprintf(stderr, "[ngpu] candidat device %08X (plausible=%d)\n", device, PlausibleDevice(base, device) ? 1 : 0);
  if (!PlausibleDevice(base, device)) return;
  for (uint32_t c : cands) {
    if (c != device) continue;
    for (Front& f : g_fronts) {
      if (&f == &g_fronts[2] || f.device) continue;
      f.device = device;
      std::fprintf(stderr, "[ngpu] D3DDevice capture a %08X (front %d)\n", device, int(&f - g_fronts));
      t_front = &f;
      return;
    }
    return;  // plus de front libre : peripherique ignore
  }
  cands[next++ & 3] = device;
}
bool IsDevice(const uint8_t*, uint32_t device) { return g.device == device; }

// ---- ombre canonique : instantane du peripherique, adresses de textures de la region E corrigees (docs/ngpu_core.md) ----
void Snapshot(const uint8_t* base, uint8_t* out) {
  xenos::Canonicalize(Layout(), base + g.device, out);
  for (uint32_t slot = 0; slot < 32; ++slot) {
    uint8_t* fetch = out + xenos::device::kFetchConstants + 24 * slot;
    uint32_t d[6];
    for (int i = 0; i < 6; ++i) d[i] = Be32(fetch + 4 * i);
    if ((d[0] & 3) != 2) continue;  // pas une texture
    const auto fix = [](uint32_t word) {
      const uint32_t addr = word & 0xFFFFF000;
      return addr >= 0xE0000000u ? (word & 0xFFF) | (addr + 0x1000) : word;
    };
    d[1] = fix(d[1]);
    if (d[5] & 0xFFFFF000) d[5] = fix(d[5]);
    for (int i = 0; i < 6; ++i) PutBe32(fetch + 4 * i, d[i]);
  }
}

// Plans de coupe utilisateur (PA_CL_UCP) : le D3D les garde dans le peripherique a +10272 (6 plans de 4 float), hors des groupes de registres de l'ombre.
constexpr uint32_t kClipPlanes = 10272;
struct ClipPlanes {
  float v[24] = {};
};
ClipPlanes CapturePlanes(const uint8_t* base) {
  ClipPlanes p;
  for (int i = 0; i < 24; ++i) p.v[i] = BeF32(base + g.device + kClipPlanes + 4 * i);
  return p;
}

// ---- shaders ----
// Objet D3D (XDK 20158) : vertex shader = en-tete de 40 octets + 832 octets d'etat de vfetch, la partie virtuelle du conteneur copiee a
// +872, pointeur vers la copie de la partie physique a +32 ; pixel shader = copie virtuelle a +40, pointeur physique a +24.
constexpr uint32_t kVsVirtual = 872, kVsPhysicalPtr = ngpu_profile::kShaderPhysicalPtr, kPsVirtual = 40, kPsPhysicalPtr = 24;

static std::string KeyName(uint64_t key) {
  char name[32];
  std::snprintf(name, sizeof name, "%016llX.spv", (unsigned long long)key);
  return name;
}

// Boucle « jouer -> reconstruire » (DASH_NGPU_MISSING=<dossier>) : le conteneur d'un shader sans SPIR-V est ecrit pour tools/dash_shaders.py.
static void WriteMissingContainer(uint64_t key, bool pixel, const std::vector<uint8_t>& container) {
  const std::string dir = MissingDir();
  if (dir.empty()) return;
  char name[48];
  std::snprintf(name, sizeof name, "/%016llX_%s.bin", (unsigned long long)key, pixel ? "PS" : "VS");
  if (FILE* f = std::fopen((dir + name).c_str(), "wb")) {
    std::fwrite(container.data(), 1, container.size(), f);
    std::fclose(f);
  }
}

// Enregistre l'objet depuis sa propre memoire (aucun crochet de creation necessaire). Renvoie nullptr si ce n'est pas un shader.
const ShaderObject* RegisterObject(const uint8_t* base, uint32_t object, bool pixel) {
  auto it = g.objects.find(object);
  if (it != g.objects.end() && it->second.pixel == pixel) return &it->second;
  if (&g != &g_fronts[2]) {
    std::lock_guard<std::mutex> lock(g_fronts[2].mutex);
    auto nit = g_fronts[2].objects.find(object);
    if (nit != g_fronts[2].objects.end() && nit->second.pixel == pixel) {
      ShaderObject info = nit->second;
      auto cit = g_fronts[2].containers.find(info.key);
      if (cit != g_fronts[2].containers.end()) {
        if (!g.containers.count(info.key)) {
          g.containers.emplace(info.key, cit->second);
          const std::string path = ShaderDir() + (std::string("/") + KeyName(info.key));
          if (EnsureCore()) {
            if (FileExists(path)) g.core->shaders().AddFile(info.key, path);
            else {
              ReportMissingShader(info.key, pixel, object);
              WriteMissingContainer(info.key, pixel, cit->second);
            }
          }
        }
        return &(g.objects[object] = std::move(info));
      }
    }
  }
  const uint32_t virt = object + (pixel ? kPsVirtual : kVsVirtual);
  const uint32_t physical = Be32(base + object + (pixel ? kPsPhysicalPtr : kVsPhysicalPtr));
  const uint8_t* c = base + virt;
  if ((Be32(c) & 0xFFFFFFEE) != 0x102A1100 || !physical) return nullptr;  // 0x102A1100/01 (dash.xex) et 0x102A1110/11 (dashnui.xex)
  if ((Be32(c) & 1) == uint32_t(pixel)) return nullptr;  // magie 0x102A1101 = vertex, 0x102A1100 = pixel
  ShaderObject info;
  info.pixel = pixel;
  info.virtual_size = Be32(c + 4);
  info.physical_size = Be32(c + 8);
  const uint8_t* shader = c + Be32(c + 0x18);
  info.microcode_offset = Be32(shader);
  const uint32_t size = Be32(shader + 4);
  if (!size || size > 0x40000 || info.virtual_size > 0x10000 || info.physical_size > 0x80000) return nullptr;
  info.key = XXH3_64bits(base + physical + info.microcode_offset, size);
  // Le front neutre (appels de creation, ou le peripherique n'est pas connu) memorise l'objet tel qu'il etait a la creation, avant que
  // la bibliotheque D3D ne patche le microcode (vfetch) : un front reel le reprend a son premier dessin (la cle doit rester celle de la
  // creation, comme quand il n'y avait qu'un seul peripherique).
  Front& neutral = g_fronts[2];
  const bool is_neutral = &g == &neutral;
  if (!pixel) {
    const uint32_t f18 = Be32(shader + 0x18), count = Be32(shader + 0x1C);
    for (uint32_t i = 0; i < count && i < 16; ++i) {
      const uint32_t v = Be32(shader + 0x24 + 4 * (f18 + i));
      info.vfetch.push_back({v & 0xFFF, (v >> 12) & 0xF});
    }
  }
  static const bool shdebug = std::getenv("DASH_NGPU_SHDEBUG") != nullptr;
  if (shdebug) std::fprintf(stderr, "[shdebug] front %d objet %08X %s cle %016llX connue=%d\n", int(&g - g_fronts), object, pixel ? "PS" : "VS", (unsigned long long)info.key, int(g.containers.count(info.key)));
  if (!g.containers.count(info.key)) {
    std::vector<uint8_t> container(info.virtual_size + info.physical_size);
    std::memcpy(container.data(), base + virt, info.virtual_size);
    std::memcpy(container.data() + info.virtual_size, base + physical, info.physical_size);
    char name[48];
    std::snprintf(name, sizeof name, "/%016llX.spv", (unsigned long long)info.key);
    const std::string path = ShaderDir() + name;
    if (!is_neutral && EnsureCore()) {
      if (FileExists(path)) {
        g.core->shaders().AddFile(info.key, path);
      } else {
        ReportMissingShader(info.key, pixel, object);
        WriteMissingContainer(info.key, pixel, container);
      }
    }
    g.containers.emplace(info.key, std::move(container));
  }
  return &(g.objects[object] = std::move(info));
}

// ---- elements de sommets : lus dans les vfetch du microcode patche (slot 0, format, decalage, pas) ----
struct Elem {
  uint32_t offset, format;
};
size_t ElementBytes(uint32_t format) {
  switch (format) {
    case 36: case 6: case 25: case 31: return 4;
    case 37: case 26: case 32: return 8;
    case 57: return 12;
    case 38: return 16;
    default: return 4;
  }
}
std::vector<Elem> Elements(const ShaderObject& vs, const uint8_t* physical, uint32_t physical_size) {
  std::vector<Elem> out;
  for (const auto& [address, usage] : vs.vfetch) {
    const uint32_t at = vs.microcode_offset + address * 12;
    if (at + 12 > physical_size) continue;
    const uint32_t w1 = Be32(physical + at + 4), w2 = Be32(physical + at + 8);
    out.push_back({((w2 >> 8) & 0x7FFFFF) * 4, (w1 >> 16) & 0x3F});
  }
  return out;
}

// Developpe rect list (8), fan (5) et quads indexes (13) en liste de triangles : le quatrieme sommet d'un rectangle = b + c - a.
void ExpandPrimitive(uint32_t prim, uint32_t count, const uint8_t* data, uint32_t stride, const uint8_t* indices, bool indices32,
                     const std::vector<Elem>& elems, std::vector<uint8_t>& out, uint32_t& out_count) {
  auto index = [&](uint32_t i) -> uint32_t {
    if (!indices) return i;
    return indices32 ? Be32(indices + 4 * size_t(i)) : Be16(indices + 2 * size_t(i));
  };
  auto vertex = [&](uint32_t i) { return data + size_t(index(i)) * stride; };
  out.clear();
  out_count = 0;
  auto emit = [&](const uint8_t* v) {
    out.insert(out.end(), v, v + stride);
    ++out_count;
  };
  std::vector<uint8_t> fourth(stride);
  auto combine = [&](const uint8_t* a, const uint8_t* b, const uint8_t* c) {
    std::memcpy(fourth.data(), c, stride);
    for (const Elem& e : elems) {
      if (e.offset + ElementBytes(e.format) > stride) continue;
      uint8_t* d = fourth.data() + e.offset;
      switch (e.format) {
        case 36: case 37: case 57: case 38: {
          const uint32_t n = e.format == 36 ? 1 : e.format == 37 ? 2 : e.format == 57 ? 3 : 4;
          for (uint32_t k = 0; k < n; ++k) {
            const float r = BeF32(b + e.offset + 4 * k) + BeF32(c + e.offset + 4 * k) - BeF32(a + e.offset + 4 * k);
            uint32_t bits;
            std::memcpy(&bits, &r, 4);
            PutBe32(d + 4 * k, bits);
          }
          break;
        }
        case 6:
          for (int k = 0; k < 4; ++k) d[k] = uint8_t(std::clamp(int(b[e.offset + k]) + c[e.offset + k] - a[e.offset + k], 0, 255));
          break;
        case 25: case 26: {
          const uint32_t n = e.format == 25 ? 2 : 4;
          for (uint32_t k = 0; k < n; ++k) {
            const int v = int(int16_t(Be16(b + e.offset + 2 * k))) + int16_t(Be16(c + e.offset + 2 * k)) - int16_t(Be16(a + e.offset + 2 * k));
            const uint16_t u = uint16_t(int16_t(std::clamp(v, -32768, 32767)));
            d[2 * k] = u >> 8;
            d[2 * k + 1] = u & 0xFF;
          }
          break;
        }
        default:
          std::memcpy(d, a + e.offset, ElementBytes(e.format));
          break;
      }
    }
    return fourth.data();
  };
  if (prim == 8) {
    for (uint32_t i = 0; i + 2 < count; i += 3) {
      const uint8_t *a = vertex(i), *b = vertex(i + 1), *c = vertex(i + 2);
      std::vector<uint8_t> dd(combine(a, b, c), combine(a, b, c) + stride);
      emit(a); emit(b); emit(c); emit(c); emit(b); emit(dd.data());
    }
  } else if (prim == 5) {
    for (uint32_t i = 1; i + 1 < count; ++i) {
      emit(vertex(0)); emit(vertex(i)); emit(vertex(i + 1));
    }
  } else if (prim == 13) {
    for (uint32_t i = 0; i + 3 < count; i += 4) {
      emit(vertex(i)); emit(vertex(i + 1)); emit(vertex(i + 2)); emit(vertex(i)); emit(vertex(i + 2)); emit(vertex(i + 3));
    }
  }
}

// ---- dessin ----
struct DrawSource {
  uint32_t primitive = 0, count = 0, stride = 0;
  const uint8_t* vertices = nullptr;   // sommets en ligne (UP / BeginVertices) ou nullptr (flux du peripherique)
  uint32_t vertex_bytes = 0;
  const uint8_t* indices = nullptr;    // indices en ligne, grand-boutistes
  bool indices32 = false;
  uint32_t start = 0, base_vertex = 0, indices_address = 0, indices_size = 0;  // dessins par flux
};

// Appelee avec g.mutex tenu. `state` : ombre figee ; `vs_physical` : microcode patche pour ce dessin.
void ExecuteDraw(const uint8_t* base, uint32_t vs_obj, uint32_t ps_obj, const uint8_t* state, const uint8_t* vs_physical, uint32_t vs_physical_size,
                 const DrawSource& src, const float* planes) {
  ++g.draws;
  auto skip = [&](const char* why) {
    ++g.skipped;
    if (g.skipped < 20 || g.skipped % 1000 == 0) NGPU_ERR("dessin %llu ignore : %s (vs %08X ps %08X, %llu ignores)", (unsigned long long)g.draws, why, vs_obj, ps_obj, (unsigned long long)g.skipped);
  };
  if (std::getenv("DASH_NGPU_NODRAW") || !EnsureCore()) return;
  if (!vs_obj) return skip("aucun vertex shader lie");
  // Sans pixel shader (SetPixelShader(NULL)), le Xenos ne produit aucune couleur : passe de profondeur / stencil seule. Mesure du
  // 2026-11-27 (My Xbox, avatar du profil connecte) : 6 dessins par image (vs 410C3FD0 / 410C44E0 du Dashboard), RB_COLOR_MASK = 0,
  // profondeur en ecriture : la passe Z de l'avatar, suivie de sa passe couleur avec shader. Rendue par un pipeline sans etage
  // fragment (ps_key 0). Un dessin sans PS qui ecrirait de la couleur n'a pas de sens : ignore, journalise une fois.
  const bool depth_only = !ps_obj;
  // Dessin sans PS dont RB_COLOR_MASK demande de la couleur (suivi du squelette de dashnui, vs 4114C150 : mesure du 2026-11-28) : sans
  // pixel shader le Xenos n'ecrit aucune couleur (comme Xenia : masque couleur force a 0) ; le dessin est rendu en profondeur / stencil
  // seuls, sur une copie de l'ombre dont le masque couleur est nul.
  std::vector<uint8_t> masked_state;
  if (depth_only && (xenos::DeviceState{state}.Reg(xenos::reg::RB_COLOR_MASK) & 0xF) != 0) {
    masked_state.assign(state, state + xenos::kCanonicalStateSize);
    uint8_t* r = masked_state.data() + xenos::RegisterOffset(xenos::reg::RB_COLOR_MASK);
    PutBe32(r, Be32(r) & ~0xFu);
    state = masked_state.data();
    static bool noted = false;
    if (!noted) {
      noted = true;
      std::fprintf(stderr, "[ngpu] dessin sans pixel shader avec masque couleur non nul (vs %08X) : rendu en profondeur seule\n", vs_obj);
    }
  }
  const ShaderObject* vs = RegisterObject(base, vs_obj, false);
  const ShaderObject* ps = depth_only ? nullptr : RegisterObject(base, ps_obj, true);
  if (!vs || (!ps && !depth_only)) return skip("objet shader illisible");
  BeginFrameIfNeeded();
  ng::DrawCall call;
  call.state.data = state;
  {  // plans de coupe utilisateur (PA_CL_CLIP_CNTL 0x2204, bits 0-5) alignes sur les axes -> rectangle de coupe ; les autres sont ignores
    const xenos::DeviceState st{state};
    const uint32_t clip = st.Reg(0x2204);
    const uint32_t enabled = (clip & (1u << 16)) ? 0 : clip & 0x3F;
    if (enabled && planes) {
      float lo[2] = {-1e30f, -1e30f}, hi[2] = {1e30f, 1e30f};  // bornes en NDC (x, y)
      bool empty = false, unsupported = false;
      for (int i = 0; i < 6; ++i) {
        if (!(enabled >> i & 1)) continue;
        const float a = planes[4 * i], b = planes[4 * i + 1], c = planes[4 * i + 2], d = planes[4 * i + 3];
        if (c != 0.0f || (a != 0.0f && b != 0.0f)) { unsupported = true; continue; }
        if (a == 0.0f && b == 0.0f) { if (d < 0.0f) empty = true; continue; }   // plan constant : tout ou rien
        const int axis = a != 0.0f ? 0 : 1;
        const float k = axis ? b : a, bound = -d / k;                          // k * v + d >= 0
        if (k > 0.0f) lo[axis] = std::max(lo[axis], bound); else hi[axis] = std::min(hi[axis], bound);
      }
      if (unsupported) {
        static int warned = 0;
        if (warned++ < 3) NGPU_ERR("plan de coupe utilisateur non aligne sur les axes : ignore");
      }
      if (lo[0] > hi[0] || lo[1] > hi[1]) empty = true;
      if (empty) { ++g.clipped; return; }
      if (lo[0] > -1e29f || hi[0] < 1e29f || lo[1] > -1e29f || hi[1] < 1e29f) {
        const float xs = st.RegF(0x210F), xo = st.RegF(0x2110), ys = st.RegF(0x2111), yo = st.RegF(0x2112);
        float px0 = lo[0] > -1e29f ? xo + xs * lo[0] : -1e30f, px1 = hi[0] < 1e29f ? xo + xs * hi[0] : 1e30f;
        float py0 = lo[1] > -1e29f ? yo + ys * lo[1] : -1e30f, py1 = hi[1] < 1e29f ? yo + ys * hi[1] : 1e30f;
        if (ys < 0) {  // y inverse : NDC y bas -> pixel y haut
          py0 = hi[1] < 1e29f ? yo + ys * hi[1] : -1e30f;
          py1 = lo[1] > -1e29f ? yo + ys * lo[1] : 1e30f;
        }
        call.has_scissor = true;
        call.scissor[0] = int32_t(std::floor(std::max(px0, -1e6f)));
        call.scissor[1] = int32_t(std::floor(std::max(py0, -1e6f)));
        call.scissor[2] = int32_t(std::ceil(std::min(px1, 1e6f)));
        call.scissor[3] = int32_t(std::ceil(std::min(py1, 1e6f)));
        if (call.scissor[2] <= call.scissor[0] || call.scissor[3] <= call.scissor[1]) { ++g.clipped; return; }
      }
    }
  }
  call.vs_key = vs->key;
  call.ps_key = ps ? ps->key : 0;  // 0 : passe de profondeur / stencil seule
  call.vs_physical = vs_physical;
  call.vs_physical_size = vs_physical_size;
  uint32_t prim = src.primitive;
  if (src.vertices) {
    uint32_t max_index = src.count;
    if (src.indices) {
      max_index = 0;
      for (uint32_t i = 0; i < src.count; ++i) {
        const uint32_t v = src.indices32 ? Be32(src.indices + 4 * size_t(i)) : Be16(src.indices + 2 * size_t(i));
        max_index = std::max(max_index, v + 1);
      }
    }
    if (prim == 5 || prim == 8 || (prim == 13 && src.indices)) {
      uint32_t out_count = 0;
      ExpandPrimitive(prim, src.count, src.vertices, src.stride, src.indices, src.indices32, Elements(*vs, vs_physical, vs_physical_size), g.scratch, out_count);
      if (!out_count) return;
      call.primitive = 4;
      call.count = out_count;
      call.inline_vertices = g.scratch.data();
      call.inline_size = uint32_t(g.scratch.size());
    } else {
      call.primitive = prim;
      call.count = src.count;
      call.inline_vertices = src.vertices;
      call.inline_size = max_index * src.stride;
      if (src.indices) {
        call.inline_indices = src.indices;
        call.indices_size = src.count * (src.indices32 ? 4 : 2);
        call.indices_32bit = src.indices32;
      }
    }
  } else {
    call.primitive = prim;
    call.count = src.count;
    call.start = src.start;
    call.base_vertex = src.base_vertex;
    call.indices_address = src.indices_address;
    call.indices_size = src.indices_size;
    call.indices_32bit = src.indices32;
  }
  {  // DASH_NGPU_DRAWRANGE="a:b" : ne dessine que les dessins a..b de chaque image (bissection) ; DASH_NGPU_DRAWINFO=<image> : etat de chaque dessin
    static uint64_t frame = ~0ull, k = 0;
    if (frame != g.frames) { frame = g.frames; k = 0; }
    ++k;
    static const char* range = std::getenv("DASH_NGPU_DRAWRANGE");
    if (range) {
      unsigned a = 0, b = ~0u;
      std::sscanf(range, "%u:%u", &a, &b);
      if (k < a || k > b) return;
    }
    if (const char* rv = std::getenv("DASH_NGPU_REGVARY"); rv && g.frames == uint64_t(std::atoll(rv))) {  // registres qui varient d'un dessin a l'autre
      static uint8_t last[xenos::kCanonicalStateSize];
      static bool have = false;
      static std::map<uint32_t, int> changed;
      if (have)
        for (uint32_t o = 10368; o < 10960; o += 4)
          if (std::memcmp(last + o, state + o, 4) && changed[o]++ == 0)
            std::fprintf(stderr, "[regvary] dessin %llu : +%u %08X -> %08X\n", (unsigned long long)k, o, Be32(last + o), Be32(state + o));
      std::memcpy(last, state, xenos::kCanonicalStateSize);
      have = true;
    }
    static const char* skip_range = std::getenv("DASH_NGPU_DRAWSKIP");
    if (skip_range) {  // "a:b" : saute les dessins a..b de chaque image
      unsigned a = 0, b = 0;
      std::sscanf(skip_range, "%u:%u", &a, &b);
      if (k >= a && k <= b) return;
    }
    if (const char* rd = std::getenv("DASH_NGPU_REGDUMP"); rd && g.frames == uint64_t(std::atoll(rd)) && (k == 46 || k == 48)) {  // image fixe, dessins 46 et 48
      for (uint32_t o = 10368; o < 10960; o += 4) std::fprintf(stderr, "[regdump %llu] +%u %08X %g\n", (unsigned long long)k, o, Be32(state + o), BeF32(state + o));
    }
    if (const char* di = std::getenv("DASH_NGPU_DRAWINFO"); di && g.frames == uint64_t(std::atoll(di))) {
      const xenos::DeviceState st{state};
      std::fprintf(stderr, "[di %llu] prim=%u n=%u stride=%u vs=%016llX ps=%016llX blend=%08X cc=%08X dc=%08X mode=%08X vp=%g,%g,%g,%g r200E=%08X r200F=%08X r2011=%08X r2012=%08X r2080=%08X\n",
                   (unsigned long long)k, prim, src.count, src.stride, (unsigned long long)vs->key, (unsigned long long)(ps ? ps->key : 0), st.Reg(0x2201), st.Reg(0x2202), st.Reg(0x2200),
                   st.Reg(0x2205), st.RegF(0x210F), st.RegF(0x2110), st.RegF(0x2111), st.RegF(0x2112), st.Reg(0x200E), st.Reg(0x200F), st.Reg(0x2011), st.Reg(0x2012), st.Reg(0x2080));
      std::fprintf(stderr, "     vsc0:");
      for (int c = 0; c < 8; ++c) std::fprintf(stderr, " %g", BeF32(state + xenos::device::kVertexConstants + 4 * c));
      std::fprintf(stderr, " | psc0:");
      for (int c = 0; c < 8; ++c) std::fprintf(stderr, " %g", BeF32(state + xenos::device::kPixelConstants + 4 * c));
      std::fprintf(stderr, " | planes(ena %X):", st.Reg(0x2204) & 0x3F);
      for (int c = 0; c < 16; ++c) std::fprintf(stderr, " %g", planes[c]);
      std::fprintf(stderr, " | v0:");
      for (int c = 0; c < 4 && src.vertices; ++c) std::fprintf(stderr, " %g", BeF32(src.vertices + 4 * c));
      std::fputc('\n', stderr);
    }
  }
  if (Evlog() && g.draws <= 40) {
    std::fprintf(stderr, "[ev] draw %llu prim=%u count=%u stride=%u vs=%016llX ps=%016llX inline=%d indexed=%d\n", (unsigned long long)g.draws, prim, src.count,
                 src.stride, (unsigned long long)vs->key, (unsigned long long)(ps ? ps->key : 0), src.vertices != nullptr, src.indices != nullptr || src.indices_address != 0);
  }
  g.core->renderer().Draw(call);
}

// Cloture le dessin ouvert par BeginVertices (appelee avec g.mutex tenu).
void CloseInline(const uint8_t* base) {
  if (!g.inl.open) return;
  g.inl.open = false;
  if (!g.inl.vertices || !g.inl.count || !g.inl.stride) return;
  DrawSource src;
  src.primitive = g.inl.primitive;
  src.count = g.inl.count;
  src.stride = g.inl.stride;
  src.vertices = base + g.inl.vertices;
  src.vertex_bytes = g.inl.count * g.inl.stride;
  ExecuteDraw(base, g.inl.vs, g.inl.ps, g.inl.state.data(), g.inl.vs_physical.data(), uint32_t(g.inl.vs_physical.size()), src, g.inl.planes);
}

// Copie de la partie physique de l'objet vertex shader tel que D3D l'a patche.
bool CopyVsPhysical(const uint8_t* base, uint32_t vs_obj, std::vector<uint8_t>& out) {
  if (!vs_obj) return false;
  const ShaderObject* vs = RegisterObject(base, vs_obj, false);
  if (!vs) return false;
  const uint32_t physical = Be32(base + vs_obj + kVsPhysicalPtr);
  out.assign(base + physical, base + physical + vs->physical_size);
  return true;
}

}  // namespace

// ----------------------------------------------------------------------------------------------------------
// Cycle de vie du GPU nul : attentes de la XDK D3D
// ----------------------------------------------------------------------------------------------------------
NGPU_HOOK(NGP_WaitFence) {
  ngpu::NullGpuCompleteNow(base, ctx.r3.u32);
  return false;
}
// (dev) : sub_92198978 attend dev+11012 == 0 ; sans file reelle le compteur (incremente par sub_921AE7B8) ne redescend jamais.
// On le remet a zero a l'entree puis on laisse le code d'origine s'executer (la boucle sort aussitot).
NGPU_HOOK(NGP_WaitBatches) {
  const uint32_t dev = ctx.r3.u32;
  if (dev) ngpu::PutBe32(base + dev + ngpu_profile::kBatchCounter, 0);
  return false;
}
// (dev, pos, taille) : GPU draine = pointeur de lecture (mot +60 du bloc de retour) a la position demandee.
NGPU_HOOK(NGP_WaitDrain) {
  const uint32_t dev = ctx.r3.u32;
  ngpu::NullGpuCompleteNow(base, dev);
  const uint32_t idp = ngpu::Be32(base + dev + ngpu_profile::kFencePtr);
  if (idp) ngpu::PutBe32(base + idp + ngpu_profile::kDrainWord, ctx.r4.u32);
  return false;
}
// (dev, a, b) : second mot du bloc de retour (+4), ecrit par le GPU ; condition de sortie ((b - mot) & 3) == 0.
NGPU_HOOK(NGP_WaitSecond) {
  const uint32_t dev = ctx.r3.u32;
  ngpu::NullGpuCompleteNow(base, dev);
  const uint32_t idp = ngpu::Be32(base + dev + ngpu_profile::kFencePtr);
  if (idp) ngpu::PutBe32(base + idp + ngpu_profile::kSecondWord, ctx.r5.u32);
  return false;
}

// ----------------------------------------------------------------------------------------------------------
// Shaders (l'objet est aussi lu paresseusement au premier dessin : ces crochets ne font qu'avancer l'enregistrement)
// ----------------------------------------------------------------------------------------------------------
NGPU_HOOK(NGP_CreateVertexShader) {
  NGPU_ORIG(NGP_CreateVertexShader);
  const uint32_t object = ctx.r3.u32;
  if (object) {
    for (int i = 0; i < kFronts; ++i) {  // l'objet est recree : les entrees des fronts reels sont perimees
      std::lock_guard<std::mutex> lock(g_fronts[i].mutex);
      g_fronts[i].objects.erase(object);
    }
    t_front = &g_fronts[2];
    std::lock_guard<std::mutex> lock(g.mutex);
    g.objects.erase(object);
    RegisterObject(base, object, false);
  }
  return true;
}
NGPU_HOOK(NGP_CreatePixelShader) {
  NGPU_ORIG(NGP_CreatePixelShader);
  const uint32_t object = ctx.r3.u32;
  if (object) {
    for (int i = 0; i < kFronts; ++i) {  // l'objet est recree : les entrees des fronts reels sont perimees
      std::lock_guard<std::mutex> lock(g_fronts[i].mutex);
      g_fronts[i].objects.erase(object);
    }
    t_front = &g_fronts[2];
    std::lock_guard<std::mutex> lock(g.mutex);
    g.objects.erase(object);
    RegisterObject(base, object, true);
  }
  return true;
}

// ----------------------------------------------------------------------------------------------------------
// Dessins
// ----------------------------------------------------------------------------------------------------------
// (dev, prim, count, stride) -> pointeur ou le jeu ecrit les sommets : le dessin est clos au prochain appel D3D suivi.
NGPU_HOOK(NGP_BeginVertices) {
  SelectFront(base, ctx.r3.u32);
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, count = ctx.r5.u32, stride = ctx.r6.u32;
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    CloseInline(base);
  }
  NGPU_ORIG(NGP_BeginVertices);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !ctx.r3.u32) return true;
  g.inl.open = true;
  g.inl.vertices = ctx.r3.u32;
  g.inl.primitive = prim;
  g.inl.count = count;
  g.inl.stride = stride;
  g.inl.vs = ngpu::Be32(base + dev + ngpu_profile::kVertexShader);
  g.inl.ps = ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  g.inl.state.resize(xenos::kCanonicalStateSize);
  Snapshot(base, g.inl.state.data());
  std::memcpy(g.inl.planes, CapturePlanes(base).v, sizeof g.inl.planes);
  if (!CopyVsPhysical(base, g.inl.vs, g.inl.vs_physical)) g.inl.vs_physical.clear();
  return true;
}
NGPU_HOOK(NGP_EndVertices) {
  SelectFront(base, ctx.r3.u32);
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    CloseInline(base);
  }
  return false;
}
// DrawIndexedVerticesUP(dev, prim, minVertex, nbSommets, nbIndices, indices, format (4 = 32 bits sinon 16), sommets, stride [pile : r1+84]).
NGPU_HOOK(NGP_DrawIndexedVerticesUP) {
  SelectFront(base, ctx.r3.u32);
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, nidx = ctx.r7.u32, pidx = ctx.r8.u32, fmt = ctx.r9.u32, pv = ctx.r10.u32;
  const uint32_t stride = ngpu::Be32(base + ctx.r1.u32 + 84);
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    CloseInline(base);
  }
  NGPU_ORIG(NGP_DrawIndexedVerticesUP);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !g.core && !EnsureCore()) return true;
  if (!nidx || !stride || stride > 1020) return true;
  const uint32_t vs = ngpu::Be32(base + dev + ngpu_profile::kVertexShader), ps = ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  if (!CopyVsPhysical(base, vs, g.vs_copy)) return true;
  Snapshot(base, g.shadow);
  DrawSource src;
  src.primitive = prim;
  src.count = nidx;
  src.stride = stride;
  src.vertices = base + pv;
  src.indices = base + pidx;
  src.indices32 = fmt & 4;
  ExecuteDraw(base, vs, ps, g.shadow, g.vs_copy.data(), uint32_t(g.vs_copy.size()), src, CapturePlanes(base).v);
  return true;
}
// DrawVertices(dev, prim, premier sommet, nombre) et DrawIndexedVertices(dev, prim, sommet de base, premier indice, nombre) : flux du peripherique.
static void StreamDraw(uint8_t* base, bool indexed, uint32_t dev, uint32_t prim, uint32_t a, uint32_t b, uint32_t n) {
  SelectFront(base, dev);
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return;
  CloseInline(base);
  const uint32_t vs = ngpu::Be32(base + dev + ngpu_profile::kVertexShader), ps = ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  if (!CopyVsPhysical(base, vs, g.vs_copy)) return;
  Snapshot(base, g.shadow);
  DrawSource src;
  src.primitive = prim;
  src.count = n;
  if (indexed) {
    const uint32_t ib = ngpu::Be32(base + dev + ngpu_profile::kIndexBuffer);
    if (!ib) return;
    src.base_vertex = a;
    src.start = b;
    src.indices32 = ngpu::Be32(base + ib) >> 31;
    src.indices_address = rex::system::kernel_memory()->GetPhysicalAddress(ngpu::Be32(base + ib + 24));
    src.indices_size = ngpu::Be32(base + ib + 28);
  } else {
    src.start = a;
  }
  ExecuteDraw(base, vs, ps, g.shadow, g.vs_copy.data(), uint32_t(g.vs_copy.size()), src, CapturePlanes(base).v);
}
NGPU_HOOK(NGP_DrawVertices) {
  TraceSeq("DrawVertices");
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, a = ctx.r5.u32, n = ctx.r6.u32;
  NGPU_ORIG(NGP_DrawVertices);
  StreamDraw(base, false, dev, prim, a, 0, n);
  return true;
}
NGPU_HOOK(NGP_DrawIndexedVertices) {
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, a = ctx.r5.u32, b = ctx.r6.u32, n = ctx.r7.u32;
  NGPU_ORIG(NGP_DrawIndexedVertices);
  StreamDraw(base, true, dev, prim, a, b, n);
  return true;
}

// ----------------------------------------------------------------------------------------------------------
// Clear, Resolve, Swap
// ----------------------------------------------------------------------------------------------------------
// ClearF(dev, drapeaux, rect*, couleur* (4 float grand-boutistes), f1 = z, r8 = stencil)
NGPU_HOOK(NGP_ClearF) {
  SelectFront(base, ctx.r3.u32);
  TraceSeq("ClearF");
  const uint32_t dev = ctx.r3.u32, flags = ctx.r4.u32, rect = ctx.r5.u32, color = ctx.r6.u32, stencil = ctx.r8.u32;
  const double z = ctx.f1.f64;
  ngpu::NullGpuAttach(dev);
  NGPU_ORIG(NGP_ClearF);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return true;
  CloseInline(base);
  BeginFrameIfNeeded();
  Snapshot(base, g.shadow);
  ng::ClearCall clear;
  clear.state.data = g.shadow;
  clear.flags = flags & 0x3F;
  if (rect) {
    clear.has_rect = true;
    for (int i = 0; i < 4; ++i) clear.rect[i] = int32_t(ngpu::Be32(base + rect + 4 * i));
  }
  for (int c = 0; c < 4 && color; ++c) clear.color[c] = ngpu::BeF32(base + color + 4 * c);
  clear.depth = float(z);
  clear.stencil = stencil;
  ++g.clears;
  if (Evlog() && g.clears <= 20)
    std::fprintf(stderr, "[ev] clear flags=%X rect=%d,%d,%d,%d color=%g,%g,%g,%g z=%g\n", flags, clear.rect[0], clear.rect[1], clear.rect[2], clear.rect[3],
                 clear.color[0], clear.color[1], clear.color[2], clear.color[3], z);
  g.core->renderer().Clear(clear);
  return true;
}
// Appel venant de dashnui.xex (base 0x9E490000, taille de l'image < 0x3A0000) : le thunk d'import conserve LR.
static bool InNui(uint32_t lr) { return lr >= 0x9E490000u && lr < 0x9E830000u; }

// ---- Resolve de dashnui : relecture CPU ----
// Le suivi du squelette de dashnui.xex lit sur le processeur le resultat de ses Resolve (pyramide de cibles reduites). Sur la console, le GPU
// l'ecrit dans la memoire invitee ; ici le rendu est dans une texture hote : apres chaque Resolve venant de dashnui, la texture est relue
// (soumission + attente, DASH_NGPU_NUIREADBACK=0 pour l'inhiber) et ecrite en memoire invitee, en pavage materiel, avec l'endianness de
// la texture de destination. Hypothese : echelle de rendu 1 (sinon la relecture est refusee et comptee).
struct NuiResolveInfo {
  uint32_t flags = 0, dest = 0, pitch = 0, height = 0, x = 0, y = 0, rw = 0, rh = 0, endian = 2, format = 0xFF;
};
static NuiResolveInfo NuiInfoFrom(const uint8_t* base, const uint8_t* shadow, uint32_t tex, uint32_t flags, const ng::ResolveCall& call) {
  const xenos::DeviceState state{const_cast<uint8_t*>(shadow)};
  NuiResolveInfo info;
  info.flags = flags;
  info.dest = state.Reg(0x2319) & 0xFFFFF000;
  info.pitch = state.Reg(0x231A) & 0x3FFF;
  info.height = (state.Reg(0x231A) >> 16) & 0x3FFF;
  int32_t rect[4] = {0, 0, int32_t(info.pitch), int32_t(info.height)};
  if (call.has_rect) std::copy(call.rect, call.rect + 4, rect);
  info.x = uint32_t(call.has_dest_point ? call.dest_x : rect[0]);
  info.y = uint32_t(call.has_dest_point ? call.dest_y : rect[1]);
  info.rw = uint32_t(rect[2] - rect[0]);
  info.rh = uint32_t(rect[3] - rect[1]);
  // La texture de destination : constante de fetch a +28 de l'objet D3D (d1 : format dans les 6 bits bas, endianness dans les bits 6-7).
  if (tex > 0x10000 && tex < 0xF0000000u && (Be32(base + tex + 28) & 3) == 2) {
    const uint32_t d1 = Be32(base + tex + 32);
    info.format = d1 & 0x3F;
    info.endian = (d1 >> 6) & 3;
  }
  return info;
}
// Ecrit `count` resultats dans les fichiers de DASH_NGPU_NUIDUMP (res_NNNN.bin : memoire invitee de la surface en pavage ; res_meta.txt).
static void NuiDump(const NuiResolveInfo& i, int seq, const char* tag) {
  const char* dir = std::getenv("DASH_NGPU_NUIDUMP");
  if (!dir) return;
  const uint32_t bytes = ((i.pitch + 31) & ~31u) * ((i.height + 31) & ~31u) * 8;  // au plus 8 octets/pixel (16_16_16_16)
  const uint8_t* mem = rex::system::kernel_memory()->TranslatePhysical(i.dest);
  char name[512];
  std::snprintf(name, sizeof name, "%s/%s_%04d.bin", dir, tag, seq);
  if (FILE* f = std::fopen(name, "wb")) {
    std::fwrite(mem, 1, bytes, f);
    std::fclose(f);
  }
  std::snprintf(name, sizeof name, "%s/%s_meta.txt", dir, tag);
  if (FILE* f = std::fopen(name, "ab")) {
    std::fprintf(f, "%04d flags=%X dest=%08X pitch=%u height=%u point=%u,%u rect=%ux%u endian=%u format=%u bytes=%u\n", seq, i.flags, i.dest, i.pitch, i.height,
                 i.x, i.y, i.rw, i.rh, i.endian, i.format, bytes);
    std::fclose(f);
  }
}
static void NuiResolved(const uint8_t* base, uint32_t tex, uint32_t lr, uint32_t flags, const ng::ResolveCall& resolve) {
  static const bool trace = std::getenv("DASH_NGPU_NUITRACE") != nullptr;
  static const bool readback = [] { const char* e = std::getenv("DASH_NGPU_NUIREADBACK"); return !e || std::strcmp(e, "0") != 0; }();
  static std::atomic<int> seq{0};
  static std::atomic<uint64_t> total_us{0}, worst_us{0}, refused{0};
  const int n = seq++;
  const NuiResolveInfo info = NuiInfoFrom(base, g.shadow, tex, flags, resolve);
  if (trace && n < 24)
    std::fprintf(stderr, "[nui-resolve] #%d flags=%X lr=%08X dest=%08X pitch=%u height=%u point=%u,%u rect=%ux%u endian=%u format=%u\n", n, flags, lr, info.dest, info.pitch,
                 info.height, info.x, info.y, info.rw, info.rh, info.endian, info.format);
  if (!readback || !info.dest || !info.pitch || !info.height) return;
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<uint8_t> data;
  uint32_t w = 0, h = 0;
  plume::RenderFormat fmt = plume::RenderFormat::UNKNOWN;
  uint32_t bpp = 0;
  float sx = 1, sy = 1;
  if (!g.core->renderer().ReadResolvedNow(info.dest, data, w, h, fmt, bpp, sx, sy) || sx != 1.0f || sy != 1.0f) {
    ++refused;
    if (trace && refused <= 8) std::fprintf(stderr, "[nui-resolve] #%d relecture refusee (format hote %d, echelle %g)\n", n, int(fmt), sx);
    return;
  }
  if (trace && n < 24) std::fprintf(stderr, "[nui-resolve] #%d hote : format %d, %u octets/pixel, %ux%u\n", n, int(fmt), bpp, w, h);
  // Region ecrite : le rectangle resolu, a partir du point de destination, dans la surface (pavage 32x32, 4 octets par pixel).
  uint8_t* mem = rex::system::kernel_memory()->TranslatePhysical(info.dest);
  const uint32_t log2bpp = bpp == 1 ? 0 : bpp == 2 ? 1 : bpp == 4 ? 2 : bpp == 8 ? 3 : 4;
  for (uint32_t row = 0; row < info.rh && info.y + row < h; ++row) {
    for (uint32_t col = 0; col < info.rw && info.x + col < w; ++col) {
      const uint32_t px = info.x + col, py = info.y + row;
      uint8_t pixel[16];
      std::memcpy(pixel, data.data() + (size_t(py) * w + px) * bpp, bpp);
      // Endianness : par mot de 32 bits des 4, 8 et 16 octets ; un pixel de 16 bits n'a que le cas 8in16 ; 8 bits : rien.
      if (bpp >= 4) xenos::SwapEndian(pixel, bpp, info.endian);
      else if (bpp == 2 && info.endian == 1) std::swap(pixel[0], pixel[1]);
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, log2bpp), pixel, bpp);
    }
  }
  const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  total_us += us;
  uint64_t prev = worst_us.load();
  while (us > prev && !worst_us.compare_exchange_weak(prev, us)) {}
  if (trace && (n + 1) % 50 == 0)
    std::fprintf(stderr, "[nui-cost] %d resolves relus : moyenne %.2f ms, pire %.2f ms, refus %llu\n", n + 1, total_us.load() / 1000.0 / (n + 1 - refused.load()),
                 worst_us.load() / 1000.0, (unsigned long long)refused.load());
  if (n < 64) NuiDump(info, n, "nat");
}
// Mode « oracle » (--gpu_plugin=xenos, DASH_NGPU_DISABLE=1, DASH_NGPU_NUIDUMP=<dir>) : le GPU emule ecrit le resultat de facon asynchrone ;
// 250 ms apres chaque Resolve de dashnui, la memoire invitee de la destination est ecrite dans les memes fichiers (orc_NNNN.bin).
extern "C" void ngpu_oracle_resolve_after(uint32_t r3, uint32_t r4, uint32_t r8, uint32_t lr, uint8_t* base) {
  static std::atomic<int> seq{0};
  if (!InNui(lr) || !std::getenv("DASH_NGPU_NUIDUMP")) return;
  const int n = seq++;
  if (n >= 64) return;
  alignas(16) static thread_local uint8_t shadow[xenos::kCanonicalStateSize];
  xenos::Canonicalize(Layout(), base + r3, shadow);
  ng::ResolveCall none;
  const NuiResolveInfo info = NuiInfoFrom(base, shadow, r8, r4, none);
  std::thread([info, n] {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    NuiDump(info, n, "orc");
  }).detach();
}
// Resolve public (dev, drapeaux, rect source*, texture, point destination*, ..., f1 = z de remise a zero) : enveloppe de 921A57B8.
NGPU_HOOK(NGP_Resolve) {
  SelectFront(base, ctx.r3.u32);
  TraceSeq("Resolve");
  const uint32_t dev = ctx.r3.u32, flags = ctx.r4.u32, rect_arg = ctx.r5.u32, point_arg = ctx.r7.u32;
  const uint32_t rect = rect_arg >= 0x10000 ? rect_arg : 0, point = point_arg >= 0x10000 ? point_arg : 0;  // dashnui passe d'autres valeurs (pas des pointeurs)
  const uint32_t tex = ctx.r8.u32;  // objet texture de destination (appels de dashnui)
  const uint32_t lr = uint32_t(ctx.lr);
  const double z = ctx.f1.f64;
  ngpu::NullGpuAttach(dev);
  NGPU_ORIG(NGP_Resolve);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return true;
  CloseInline(base);
  BeginFrameIfNeeded();
  Snapshot(base, g.shadow);
  ng::ResolveCall resolve;
  resolve.state.data = g.shadow;
  resolve.flags = flags;
  if (rect) {
    resolve.has_rect = true;
    for (int i = 0; i < 4; ++i) resolve.rect[i] = int32_t(ngpu::Be32(base + rect + 4 * i));
  }
  if (point) {
    resolve.has_dest_point = true;
    resolve.dest_x = int32_t(ngpu::Be32(base + point));
    resolve.dest_y = int32_t(ngpu::Be32(base + point + 4));
  }
  resolve.clear_depth = float(z);
  ++g.resolves;
  const uint32_t dest = xenos::DeviceState{g.shadow}.Reg(0x2319);  // RB_COPY_DEST_BASE
  if (!(flags & 4)) g.front_buffer = dest;
  if (Evlog() && g.resolves <= 20)
    std::fprintf(stderr, "[ev] resolve flags=%X rect=%d,%d,%d,%d point=%d,%d dest=%08X pitch=%08X\n", flags, resolve.rect[0], resolve.rect[1], resolve.rect[2],
                 resolve.rect[3], resolve.dest_x, resolve.dest_y, dest, xenos::DeviceState{g.shadow}.Reg(0x231A));
  g.core->renderer().Resolve(resolve);
  if (InNui(lr)) NuiResolved(base, tex, lr, flags, resolve);
  return true;
}
// InsertCallback(dev, type, fonction, contexte) : voir null_gpu.cpp. Seulement pour les appels de dashnui.xex (la chaine de suivi du
// squelette en depend) ; ceux de la bibliotheque D3D elle-meme (sub_921966E0...) gardent leur comportement, sans GPU pour les executer.
#ifdef NGP_InsertCallback
NGPU_HOOK(NGP_InsertCallback) {
  const uint32_t type = ctx.r4.u32, fn = ctx.r5.u32, context = ctx.r6.u32, lr = uint32_t(ctx.lr);
  NGPU_ORIG(NGP_InsertCallback);
  static const bool relay = [] { const char* e = std::getenv("DASH_NGPU_GPUCALLBACKS"); return !e || std::strcmp(e, "0") != 0; }();  // =0 : diagnostic (ancien comportement)
  if (relay && InNui(lr)) ngpu::NullGpuInsertCallback(type, fn, context);
  return true;
}
#endif
// BeginTiling : non suivi (rendu sans tuiles) ; l'effacement qu'il emet passe par ClearF.
NGPU_HOOK(NGP_BeginTiling) {
  TraceSeq("BeginTiling");
  ++g.tiling;
  if (Evlog() && g.tiling <= 5) std::fprintf(stderr, "[ev] BeginTiling flags=%X count=%u\n", ctx.r4.u32, ctx.r5.u32);
  return false;
}

// Swap : soumet l'image, recupere celle terminee (le noyau a une image de retard) et la presente.
NGPU_HOOK(NGP_Swap) {
  SelectFront(base, ctx.r3.u32);
  TraceSeq("Swap");
  // DASH_NGPU_TRACE_SWAP=1 : trace le Swap du Dashboard. Sans lui, le presentateur ne recoit
  // aucune image — d'ou un ecran noir meme quand le HUD dessine. Sert a savoir si le Dashboard
  // atteint sa fonction de presentation (0x9218EAB0, qui appelle VdSwap).
  if (std::getenv("DASH_NGPU_TRACE_SWAP")) {
    static std::atomic<long> n{0};
    if (++n <= 5) std::fprintf(stderr, "[swap] NGP_Swap atteint (%ld)\n", n.load());
  }
  const uint32_t dev = ctx.r3.u32;
  ngpu::NullGpuAttach(dev);
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (IsDevice(base, dev) && EnsureCore()) {
      CloseInline(base);
      ng::Renderer& renderer = g.core->renderer();
      BeginFrameIfNeeded();
      if (Evlog() && g.frames < 5) std::fprintf(stderr, "[ev] swap %llu front=%08X draws=%llu clears=%llu resolves=%llu skipped=%llu\n", (unsigned long long)g.frames,
                                                g.front_buffer, (unsigned long long)g.draws, (unsigned long long)g.clears, (unsigned long long)g.resolves, (unsigned long long)g.skipped);
      const auto diag_t0 = std::chrono::steady_clock::now();
      renderer.EndFrame(g.front_buffer);
      const auto diag_t1 = std::chrono::steady_clock::now();
      g.in_frame = false;
      g.frames++;
      auto diag_t2 = diag_t1;
      auto diag_t3 = diag_t1;
      if (const uint32_t* pixels = renderer.presented()) {
        static std::vector<uint32_t> composed;
        if (ngpu::HudComposite) {  // le HUD de XAM (boite de message...) est superpose a l'image du Dashboard
          composed.assign(pixels, pixels + size_t(renderer.presented_width()) * renderer.presented_height());
          if (ngpu::HudComposite(composed.data(), renderer.presented_width(), renderer.presented_height())) pixels = composed.data();
        }
        // Le Guide n'est PLUS une lame dessinee par le titre : sur Xbox 360 c'est une interface de
        // XAM (XamShowGuideUI). Mais ce point d'appel reste celui qui LIT le bouton Guide (0x0400)
        // une fois par image, et c'est lui qui declenche la demande de Guide de la console
        // (dash::hudui::RequestGuide). Retirer la composition sans garder cette lecture laissait le
        // bouton Guide sans effet : mesure du 2026-11-20, aucune ligne [guide] dans le journal.
        // La lame maison n'est composee que si DASH_GUIDE_LEGACY=1 (diagnostic).
        static const bool legacy_guide = std::getenv("DASH_GUIDE_LEGACY") != nullptr;
        if (ngpu::GuideComposite) {
          if (composed.size() != size_t(renderer.presented_width()) * renderer.presented_height())
            composed.assign(pixels, pixels + size_t(renderer.presented_width()) * renderer.presented_height());
          // GuideFrame lit les entrees et, hors mode legacy, appelle RequestGuide() sur front montant ;
          // il ne dessine que si la lame est ouverte (jamais hors legacy).
          if (ngpu::GuideComposite(composed.data(), renderer.presented_width(),
                                   renderer.presented_height()) && legacy_guide)
            pixels = composed.data();
        }
        if (const char* dm = std::getenv("DASH_NGPU_DUMP")) {  // "<image>:<fichier.ppm>" : image presentee par le noyau
          char* colon = nullptr;
          const unsigned long want = std::strtoul(dm, &colon, 10);
          if (colon && *colon == ':' && want == g.frames) {
            if (FILE* f = std::fopen(colon + 1, "wb")) {
              const uint32_t w = renderer.presented_width(), h = renderer.presented_height();
              std::fprintf(f, "P6\n%u %u\n255\n", w, h);
              for (size_t i = 0; i < size_t(w) * h; ++i) {
                const uint8_t rgb[3] = {uint8_t((pixels[i] & 1023) >> 2), uint8_t(((pixels[i] >> 10) & 1023) >> 2), uint8_t(((pixels[i] >> 20) & 1023) >> 2)};
                std::fwrite(rgb, 1, 3, f);
              }
              std::fclose(f);
            }
          }
        }
        diag_t2 = std::chrono::steady_clock::now();
        VkPresentPacked(pixels, renderer.presented_width(), renderer.presented_height());
        diag_t3 = std::chrono::steady_clock::now();
      } else {
        diag_t2 = std::chrono::steady_clock::now();
        VkPresent();
        diag_t3 = std::chrono::steady_clock::now();
      }
      static const bool diag_on = std::getenv("DASH_NGPU_DIAG") != nullptr;  // mesure de temps par image : opt-in
      if (diag_on) {  // mesure seule : moyennes sur 600 images
        using ms = std::chrono::duration<double, std::milli>;
        static double s_rendu = 0, s_copie = 0, s_present = 0;
        static int s_n = 0;
        static std::chrono::steady_clock::time_point s_debut = diag_t0;
        s_rendu += ms(diag_t1 - diag_t0).count();
        s_copie += ms(diag_t2 - diag_t1).count();
        s_present += ms(diag_t3 - diag_t2).count();
        if (++s_n == 600) {
          const double dt = std::chrono::duration<double>(diag_t3 - s_debut).count();
          std::fprintf(stderr, "[ngpu-diag] fps=%.1f rendu_ms=%.3f copie_ms=%.3f present_ms=%.3f\n", dt > 0 ? 600.0 / dt : 0.0,
                       s_rendu / 600, s_copie / 600, s_present / 600);
          s_rendu = s_copie = s_present = 0;
          s_n = 0;
          s_debut = diag_t3;
        }
      }
      if (g.frames == 1 || g.frames % 600 == 0) {
        for (const auto& [what, n] : renderer.stats()) NGPU_LOG("noyau : %s : %u", what.c_str(), n);
        if (std::getenv("DASH_NGPU_STATS"))
          for (const auto& [what, n] : renderer.stats()) std::fprintf(stderr, "[ngpu] image %llu : %s : %u\n", (unsigned long long)g.frames, what.c_str(), n);
      }
    }
  }
  NGPU_ORIG(NGP_Swap);
  ngpu::NextFrame();
  return true;
}

namespace ngpu {
static std::atomic<uint64_t> g_frame{0};
uint64_t FrameCounter() { return g_frame.load(); }
void NextFrame() { g_frame++; }
}  // namespace ngpu
